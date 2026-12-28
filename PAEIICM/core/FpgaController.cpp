#include "FpgaController.h"
#include <stdexcept>
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#endif
namespace paf8
{
using S = ControllerState;
using I = StopIntent;
using namespace Paf8Protocol;
using Clock = std::chrono::system_clock;
static bool idle(Status s)
{
    return (s.state == 0 || s.state == 3) && !s.fault && s.quiescent;
}
FpgaController::FpgaController(std::shared_ptr<SerialTransport> t, int p, int i)
    : io(std::move(t)), pollMs(p), idleMs(i), worker(&FpgaController::work, this)
{
}
FpgaController::~FpgaController()
{
    shuttingDown_ = true;
    {
        Lock l(mutex);
        quit = true;
        cancelBackground_ = true;
        wake.notify_one();
    }
    worker.join();
    finishMotion(nullptr);
}
ControllerSnapshot FpgaController::snapshot()
{
    Lock l(mutex);
    return view;
}
void FpgaController::transition(S state, std::string msg)
{
    if (state == S::Running || state == S::ConnectedIdle)
        nextPoll_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(state == S::Running ? pollMs : idleMs);
    view.state = state;
    view.message = view.port + " " + msg;
    bumpRevision();
    wake.notify_one();
}
void FpgaController::release()
{
    finishMotion(nullptr);
    io->close();
    opened = false;
    view.verified = false;
    view.firmwareMinor = 0;
    view.warmupBoundaryTicks = 0;
    view.stale = view.report.has_value();
    ++view.connectionGen;
}
void FpgaController::clearRun()
{
    view.report.reset();
    view.statusRequestedAt = {};
    view.raw.clear();
    view.hasPlanSummary = view.plannedFinite = false;
    view.plannedSequenceEnd = 0;
    view.plannedActive.fill(0);
    view.plannedCounts.fill(0);
}
bool FpgaController::connectAsync(std::string port)
{
    Lock l(mutex);
    if (view.state != S::Disconnected || port.empty())
        return false;
    clearRun();
    view.port = port;
    view.closeReady = false;
    view.activeRunId = 0;
    view.takeover = false;
    ++view.connectionGen;
    ++view.opGen;
    transition(S::Connecting, "连接中");
    return true;
}
void FpgaController::setBuzzerAlertOnly(bool value)
{
    Lock l(mutex);
    buzzerAlertOnly_ = value;
    buzzerSyncPending_ = true;
    wake.notify_one();
}
bool FpgaController::startRun(Compiled c)
{
    Lock l(mutex);
    return submit(std::move(c), false);
}
bool FpgaController::returnMotor()
{
    Lock l(mutex);
    if (view.state != S::ConnectedIdle || !view.remaining || !view.verified || view.takeover ||
        motionConnection != view.connectionGen || !lastId || motionOp != view.opGen)
        return false;
    auto c = original.settings;
    c.switches = {true,false,false,false,false};
    c.warmup.enabled = false;
    c.motor.clockwise = !original.clockwise;
    c.motor.totalSteps = view.remaining;
    auto id = lastId;
    do { ++id; } while (!id || id == original.runId || id == lastId);
    try {
        auto back = compile(c,id);
        if (back.config[0]!=1 || back.pulses[0].count!=view.remaining) return false;
        back.config[2] = original.config[2];
        return submit(std::move(back),true);
    } catch (const std::exception& ex) {
        transition(S::ConnectedIdle,ex.what());
        return false;
    }
}
void FpgaController::observeCounts(const Status& s)
{
    for (int i : visible) {
        auto n = s.counts[i];
        invalid[i] |= n < observed[i] || n == UINT32_MAX ||
                      (plan.groups && n > plan.pulses[i].count);
        observed[i] = n;
    }
}
void FpgaController::finishMotion(const Status* s)
{
    if (s) observeCounts(*s);
    if (scan) {
        scan->valid = s != nullptr;
        if (s) scan->result = *s;
        scan->invalid = invalid;
        scan->end.store(ScanRun::now());
        scan.reset();
    }
    view.remaining = 0;
    if (!s || !plan.hasMotor || invalid[0] || view.takeover || !view.verified ||
        !view.startAckAt.time_since_epoch().count() || s->runId != plan.runId ||
        (view.returning && (s->counts[0] > target || (s->state == 3 && s->counts[0] != target))))
    {
        view.returnHasDaq = false;
        return;
    }
    const auto steps = s->counts[0];
    if (!view.returning)
    {
        original = plan;
        view.returnHasDaq = original.hasDaq;
    }
    view.remaining = view.returning ? target - steps : steps;
    if (!view.remaining)
        view.returnHasDaq = false;
    view.returnClockwise = !original.clockwise;
    lastId = s->runId;
    lastSteps = steps;
    motionConnection = view.connectionGen;
    motionOp = view.opGen;
}
bool FpgaController::submit(Compiled c, bool returning)
{
    if (view.state != S::ConnectedIdle || !c.runId)
        return false;
    if (c.requiresV68() && view.firmwareMinor < 8)
    {
        transition(S::ConnectedIdle, "当前固件为 PAF8 v6.7，无电机运行需要 PAF8 v6.8 固件（请将新版 BOOT.bin 拷入 SD 卡）");
        return false;
    }
    view.warmupBoundaryTicks = c.warmupBoundaryTicks;
    target = returning ? view.remaining : 0;
    view.remaining = 0;
    if (!returning)
        view.returnHasDaq = false;
    view.returning = returning;
    view.returnPreflight.reset();
    view.returnPreflightRaw.clear();
    observed = {};
    invalid = {};
    plan = std::move(c);
    view.activeRunId = plan.runId;
    clearRun();
    view.stale = false;
    view.startAckAt = {};
    view.startSentAt = {};
    view.takeover = false;
    startAttempted_ = false;
    ++view.opGen;
    transition(S::Starting, "启动中");
    return true;
}
void FpgaController::stopping(I why, std::string msg, bool requested)
{
    // The motion credential is immutable while Stopping holds the operation.
    recheckIdle_ = requested && why == I::KeepConnected && view.state == S::ConnectedIdle &&
        view.remaining && lastId && view.verified && !view.takeover &&
        motionConnection == view.connectionGen && motionOp == view.opGen;
    allowFinalPublish_ = requested && view.state == S::Running;
    stoppingStart_ = view.state == S::Starting;
    stopDaqWidthKnown_ = view.state == S::Running && !view.takeover && plan.hasDaq &&
                         plan.runId == view.activeRunId && plan.pulses[7].width > 0;
    stopDaqWidthTicks_ = stopDaqWidthKnown_ ? plan.pulses[7].width : 0;
    stopRunId_ = view.activeRunId;
    stopConnGen_ = view.connectionGen;
    temporary = view.state == S::Disconnected;
    cancelConnect = view.state == S::Connecting && !view.verified;
    intent = why;
    cancelBackground_ = true;
    ++view.opGen;
    transition(S::Stopping, msg);
}
bool FpgaController::stopRun(I why, std::string port, std::optional<uint64_t> expectedRunningOp)
{
    Lock l(mutex);
    // A conditional STOP must never adopt a concurrent protection stop or supersede DONE.
    if (expectedRunningOp && (view.state != S::Running || view.opGen != *expectedRunningOp))
        return false;
    if (view.state == S::Stopping)
    {
        if (why == I::CloseAppAfter || (why == I::DisconnectAfter && intent == I::KeepConnected))
            intent = why;
        return true;
    }
    if (view.state == S::Disconnected)
    {
        if (why != I::DirectUnconnected || port.empty())
            return false;
        view.port = port;
        view.closeReady = false;
        ++view.connectionGen;
    }
    else if (why == I::DirectUnconnected)
        return false;
    if (view.state == S::Uncertain && why != I::KeepConnected)
        return false;
    stopping(why, "正在停止", true);
    return true;
}
bool FpgaController::resetConfirmed()
{
    Lock l(mutex);
    if (view.state != S::Uncertain)
        return false;
    release();
    ++view.opGen;
    view.takeover = false;
    startAttempted_ = false;
    transition(S::Disconnected, "高危警告：用户二次确认设备已断电或停止，手动解除锁定");
    return true;
}
// Only the worker owns the handle. Keep the snapshot mutex free during I/O.
void FpgaController::confirm(Lock &l)
{
    const std::atomic<bool> never{false};
    bool trusted = false;
    bool ok = false, stopWritten = false;
    auto reason = view.message.substr(view.port.size() + 1);
    bool reopened = false;
    Status finalStatus;
    Bytes finalRaw;
    Clock::time_point finalAt;
    std::chrono::steady_clock::time_point finalRequestedAt;
    auto port = view.port;
    using namespace std::chrono_literals;
    using Steady = std::chrono::steady_clock;
    using Ms = std::chrono::milliseconds;
    const Ms budget(stopDaqWidthKnown_ ? (uint64_t(stopDaqWidthTicks_) + 49999) / 50000 + 100 : 1000);
    std::optional<Steady::time_point> drainDeadline;
#ifdef _WIN32
    // With the default Windows tick, six 5 ms sleeps can exhaust the
    // entire drain budget. Request fine resolution only while polling.
    struct PollResolution {
        bool active = timeBeginPeriod(1) == TIMERR_NOERROR;
        ~PollResolution() { if (active) timeEndPeriod(1); }
    };
    std::optional<PollResolution> resolution;
#endif
    if (!cancelConnect)
    {
        l.unlock();
        for (int n = 0; n < 2 && !ok; n++)
        {
            try
            {
                if (!opened)
                {
                    reopened = true;
                    io->open(port);
                    opened = true;
                }
                stopWritten = true;
                try
                {
                    check(0x23, io->exchange(frame(0x23), never));
                }
                catch (const std::exception &e)
                {
                    reason += " / STOP: " + std::string(e.what());
                }
                finalRequestedAt = std::chrono::steady_clock::now();
                finalRaw = io->exchange(frame(0x24), never);
                finalAt = Clock::now();
                finalStatus = check(0x24, finalRaw);
                // The board can be IDLE while DAQ_SYNC finishes an asserted
                // pulse. Only a clean busy reply permits STATUS-only polling.
                while (!finalStatus.state && !finalStatus.fault && !finalStatus.quiescent && !shuttingDown_)
                {
                    if (!drainDeadline) {
                        drainDeadline = Steady::now() + budget;
#ifdef _WIN32
                        resolution.emplace();
#endif
                    }
                    auto left = std::chrono::ceil<Ms>(*drainDeadline - Steady::now());
                    if (left <= 0ms) break;
                    std::this_thread::sleep_for(std::min(5ms, left));
                    finalRequestedAt = Steady::now();
                    if (finalRequestedAt >= *drainDeadline || shuttingDown_) break;
                    left = std::chrono::ceil<Ms>(*drainDeadline - finalRequestedAt);
                    finalRaw = io->exchangeWithTimeout(frame(0x24), shuttingDown_, std::clamp(left, 20ms, 900ms));
                    finalAt = Clock::now();
                    finalStatus = check(0x24, finalRaw);
                }
                if (shuttingDown_ || (drainDeadline && !finalStatus.state && !finalStatus.fault &&
                                      !finalStatus.quiescent && Steady::now() >= *drainDeadline)) {
                    reason += " / DAQ 收尾等待超时仍未静止";
                    break;
                }
                ok = finalStatus.state == 0 && idle(finalStatus);
            }
            catch (const std::exception &e)
            {
                reason += " / " + std::string(e.what());
                if (shuttingDown_ || (drainDeadline && Steady::now() >= *drainDeadline)) break;
                if (!opened && temporary)
                    break;
                if (opened)
                {
                    io->close();
                    opened = false;
                }
            }
        }
        l.lock();
    }
    if (cancelConnect || (temporary && !opened && !stopWritten))
    {
        release();
        view.closeReady = intent == I::CloseAppAfter;
        transition(S::Disconnected, cancelConnect ? "连接已取消" : "无法打开串口 " + port + "，未发送 STOP");
        return;
    }
    if (!ok)
    {
        release();
        transition(S::Uncertain, reason + " / 停止未确认：请恢复原串口并点击停止运行");
        return;
    }
    // An IDLE reply proves the stop, but CONFIG may pair a new runId with old counts.
    if (allowFinalPublish_ && !reopened && stopRunId_ && finalStatus.runId == stopRunId_ &&
        view.connectionGen == stopConnGen_ && finalStatus.state == 0 && !finalStatus.fault && finalStatus.quiescent)
    {
        trusted = !view.takeover;
        view.report = finalStatus;
        view.raw = std::move(finalRaw);
        view.receivedAt = finalAt;
        view.statusRequestedAt = finalRequestedAt;
        view.stale = false;
    }
    else if (allowFinalPublish_)
        reason += " / 停机终值未确认（串口重开或 runId 不匹配）";
    else if (stoppingStart_)
        reason += startAttempted_ ? " / 本轮启动未确认，最终计数未确认" : " / 本轮未启动，最终计数未确认";
    view.takeover = false;
    startAttempted_ = false;
    if (recheckIdle_ && !reopened && !quit && intent == I::KeepConnected && view.verified &&
        motionConnection == view.connectionGen && motionOp + 1 == view.opGen &&
        !finalStatus.state && !finalStatus.fault && finalStatus.quiescent &&
        finalStatus.runId == lastId && finalStatus.counts[0] == lastSteps)
        motionOp = view.opGen;
    else
        finishMotion(trusted ? &finalStatus : nullptr);
    view.closeReady = intent == I::CloseAppAfter;
    if (intent != I::KeepConnected || !view.verified || reopened)
        release();
    transition(opened ? S::ConnectedIdle : S::Disconnected, reason + " / STOP 已确认 IDLE");
}
void FpgaController::work()
{
    Lock l(mutex);
    while (!quit)
    {
        auto state = view.state;
        if (state == S::Disconnected || state == S::Uncertain)
        {
            wake.wait(l);
            continue;
        }
        if (state == S::Stopping)
        {
            confirm(l);
            continue;
        }
        // Settings wake the worker without moving the STATUS deadline.
        bool sync = state == S::Starting && buzzerSyncPending_;
        if ((state == S::ConnectedIdle || state == S::Running) && std::chrono::steady_clock::now() < nextPoll_)
        {
            if (!buzzerSyncPending_)
            {
                wake.wait_until(l, nextPoll_);
                continue;
            }
            sync = true;
        }
        auto cg = view.connectionGen, op = view.opGen;
        auto current = [&] { return !quit && view.connectionGen == cg && view.opGen == op; };
        cancelBackground_ = false;
        Bytes raw;
        std::string stage;
        std::chrono::steady_clock::time_point statusRequestedAt;
        auto exchange = [&](int cmd, const std::string &name, const Bytes &payload) {
            stage = name;
            auto request = frame(cmd, payload);
            if (cmd == 0x24)
                statusRequestedAt = std::chrono::steady_clock::now();
            l.unlock();
            raw = io->exchange(request, cancelBackground_);
            l.lock();
            if (!current())
                throw std::runtime_error("已取消");
        };
        auto ask = [&](int cmd, const std::string &name, const Bytes &payload = Bytes{}) {
            exchange(cmd, name, payload);
            if (cmd == 0x20)
            {
                view.firmwareMinor = checkCaps(raw).minor;
                return Status{};
            }
            return check(cmd, raw);
        };
        auto publish = [&](Status s) {
            view.report = s;
            view.raw = raw;
            view.receivedAt = Clock::now();
            view.statusRequestedAt = statusRequestedAt;
            view.stale = false;
            bumpRevision();
        };
        try
        {
            if (sync)
            {
                const bool value = buzzerAlertOnly_;
                if (view.firmwareMinor < 8 || buzzerUnsupported_)
                {
                    view.buzzerMessage = "当前固件不支持蜂鸣器设置，需要含 0x27 的 PAF8 v6.8";
                    buzzerSyncPending_ = false;
                }
                else
                {
                    // Only transport failures escape to the protection path.
                    exchange(0x27, "BUZZER_MODE", {uint8_t(value)});
                    buzzerSyncPending_ = buzzerAlertOnly_ != value;
                    try
                    {
                        check(0x27, raw);
                        if (buzzerSyncPending_)
                            continue;
                        view.buzzerMessage = value ? "蜂鸣器仅故障/急停报警已生效" : "蜂鸣器全部提示已生效";
                    }
                    catch (const Rejected &e)
                    {
                        if (e.reason == 3)
                        {
                            buzzerUnsupported_ = true;
                            buzzerSyncPending_ = false;
                            view.buzzerMessage = std::string("当前固件不支持蜂鸣器设置：") + e.what();
                        }
                        else
                            view.buzzerMessage = std::string("蜂鸣器设置未确认：") + e.what();
                    }
                    catch (const std::runtime_error &e)
                    {
                        view.buzzerMessage = std::string("蜂鸣器设置未确认：") + e.what();
                    }
                }
                ++view.buzzerRevision;
                bumpRevision();
                continue;
            }
            if (state == S::Connecting)
            {
                stage = "打开串口";
                auto port = view.port;
                l.unlock();
                io->open(port);
                opened = true;
                l.lock();
                if (!current())
                    continue;
                ask(0x20, "CAPS 握手");
                auto s = ask(0x24, "初始状态读取");
                view.verified = true;
                buzzerUnsupported_ = false;
                buzzerSyncPending_ = view.firmwareMinor >= 8 || buzzerAlertOnly_;
                view.activeRunId = s.runId;
                if (s.fault || s.state == 4 || (s.state != 2 && !s.quiescent))
                {
                    transition(S::Uncertain, "板端故障或非空闲，请停止运行");
                }
                else if (s.state == 2)
                {
                    view.takeover = true;
                    publish(s);
                    transition(S::Running, "警告：接管板端运行，请核对设备");
                }
                else if (s.state == 1)
                    stopping(I::KeepConnected, "清除 ARMED");
                else
                    transition(S::ConnectedIdle, "已连接 PAF8 v6." + std::to_string(view.firmwareMinor));
            }
            else if (state == S::Starting)
            {
                const auto prior = ask(0x24, "STATUS 预检");
                if (view.returning) {
                    view.returnPreflight=prior;
                    view.returnPreflightRaw=raw;
                }
                if (!idle(prior))
                    throw std::runtime_error("板端未空闲");
                if (view.returning && (!current() || !view.verified || view.takeover ||
                    cg != motionConnection || op != motionOp+1 || !lastId ||
                    prior.runId != lastId || prior.counts[0] != lastSteps)) {
                    view.returnHasDaq = false;
                    transition(S::ConnectedIdle, "复位 STATUS 失配，取消返回。期望 ID/STEP " +
                        std::to_string(lastId)+"/"+std::to_string(lastSteps)+" 实读 "+
                        std::to_string(prior.runId)+"/"+std::to_string(prior.counts[0]));
                    continue;
                }
                ask(0x21, "CONFIG", plan.config);
                ask(0x26, "AUX", plan.aux);
                ask(0x25, "MOTION", plan.motion);
                auto s = ask(0x24, "STATUS 自检");
                if (s.state != 1 || s.fault || !s.quiescent || s.runId != plan.runId)
                    throw std::runtime_error("ARMED 自检失败");
                // Wait outside the controller mutex for synchronous UI submission.
                l.unlock();
                io->beforeStart();
                l.lock();
                if (!current()) continue;
                startAttempted_ = true;
                view.runOrigin = std::chrono::steady_clock::now();
                view.startSentAt = Clock::now();
                if (!view.returning && plan.hasDaq) {
                    scan = std::make_shared<ScanRun>();
                    scan->plan=plan;
                    scan->connection=cg;
                    scan->operation=op;
                    scan->firmware=view.firmwareMinor;
                    scan->port=view.port;
                    scan->wallMs=std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now().time_since_epoch()).count();
                    scan->sent=ScanRun::now();
                    std::atomic_store(&currentScan,scan);
                }
                ask(0x22, "START", plan.start);
                if (scan) scan->ack.store(ScanRun::now());
                view.startAckAt = Clock::now();
                view.hasPlanSummary = true;
                view.plannedFinite = plan.groups > 0;
                view.plannedSequenceEnd = plan.sequenceEnd;
                for (int g = 0; g < 8; ++g)
                {
                    view.plannedActive[g] = plan.pulses[g].period != 0;
                    view.plannedCounts[g] = plan.pulses[g].count;
                }
                transition(S::Running, "START 已确认");
            }
            else
            {
                auto s = ask(0x24, "STATUS 轮询");
                nextPoll_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(state == S::Running ? pollMs : idleMs);
                if (state == S::ConnectedIdle)
                {
                    if (view.remaining && (s.runId!=lastId || s.counts[0]!=lastSteps)) {
                        view.remaining=0;
                        view.returnHasDaq = false;
                        transition(S::ConnectedIdle,"最近运动身份或步数已变化，复位已失效");
                    }
                    if (!idle(s))
                    {
                        view.remaining=0;
                        view.returnHasDaq = false;
                        view.activeRunId = s.runId;
                        transition(S::Uncertain, "空闲探测异常，请停止运行");
                    }
                }
                else
                {
                    if (s.runId != view.activeRunId || s.fault || (s.state != 2 && !(s.state == 3 && s.quiescent)))
                        throw std::runtime_error("runId 或板端状态异常");
                    auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - view.runOrigin);
                    if (!view.takeover && elapsed.count() + 0.5 < double(view.warmupBoundaryTicks) / kClockHz &&
                        (s.counts[0] || s.counts[4] || s.counts[6] || s.counts[7]))
                    {
                        stopping(I::KeepConnected, "预热期时序异常：电机、DAQ 或激光 Q 提前触发");
                        continue;
                    }
                    if (!view.takeover) observeCounts(s);
                    publish(s);
                    if (s.state == 3)
                    {
                        if (!view.takeover) finishMotion(&s);
                        view.takeover = false;
                        startAttempted_ = false;
                        transition(S::ConnectedIdle, "运行完成 DONE");
                    }
                }
            }
        }
        catch (const std::exception &e)
        {
            if (!l.owns_lock())
                l.lock();
            if (!current())
                continue;
            auto error = stage + " 失败：" + e.what();
            if (state == S::Connecting || state == S::ConnectedIdle)
            {
                release();
                transition(S::Disconnected, error + "，连接已断开");
            }
            else
                stopping(I::KeepConnected, error + (startAttempted_ ? "，正在确认停机" : "，清除配置"));
        }
    }
    io->close();
}
} // namespace paf8
