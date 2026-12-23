#include "Paf8Protocol.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
namespace paf8
{
uint64_t Compiled::edge(int g, uint64_t i) const
{
    auto &p = pulses.at(g);
    return p.delay + (g ? i * p.period : (i / groupSize) * cycleTicks + (i % groupSize) * p.period);
}
namespace Paf8Protocol
{
static void require(bool ok, const std::string &msg)
{
    if (!ok)
        throw std::runtime_error(msg);
}
static void put(Bytes &b, int pos, uint64_t n, int size = 4)
{
    for (int i = 0; i < size; i++)
        b.at(pos + i) = uint8_t(n >> (8 * i));
}
static uint32_t get(const Bytes &b, int pos)
{
    uint32_t n = 0;
    for (int i = 0; i < 4; i++)
        n |= uint32_t(b.at(pos + i)) << (8 * i);
    return n;
}
static uint32_t ticks(double value, unsigned min, const std::string &field)
{
    require(std::isfinite(value) && value >= 0 && value < double(UINT32_MAX) + 0.5, field + "超出时钟范围");
    auto n = std::llround(value);
    require(n >= min, field + "过小");
    return uint32_t(n);
}
Compiled compile(ControlConfig c, uint32_t id)
{
    auto &ch = c.channels;
    require(id, "runId 不能为零");
    const auto &sw = c.switches;
    require(sw.motor || sw.laser || sw.daq, "请至少开启一项输出");
    require(!sw.laser || sw.laser1 || sw.laser2, "请至少选择一组激光器");
    auto P = c.motor.stepsPerCycle, N = c.motor.totalSteps;
    require(P, "每周期 STEP 数须 ≥ 1");
    Compiled out;
    out.settings = c;
    out.runId = id;
    out.groupSize = P;
    out.hasMotor = sw.motor;
    out.hasLaser = sw.laser;
    out.hasDaq = sw.daq;
    out.clockwise = sw.motor && c.motor.clockwise;
    auto &a = out.pulses;
    auto &b = out.config;
    b.resize(251);
    b[1] = motor1InitialDirHigh(out.hasMotor, out.clockwise);
    put(b, 3, id);
    for (int g : visible)
    {
        const auto &s = ch[g];
        std::string label = std::string(names[g]) + " ";
        require(std::isfinite(s.frequencyHz) && s.frequencyHz > 0, label + "周期频率须为正数");
        require(std::isfinite(s.widthUs) && s.widthUs > 0, label + "宽度须为正数");
        require(std::isfinite(s.delayUs), label + "延迟无效");
    }
    for (int g : visible)
    {
        const auto &s = ch[g];
        if (!c.channelActive(g))
            continue;
        std::string label = std::string(names[g]) + " ";
        auto &t = a[g];
        double hz = s.frequencyHz;
        t.period = ticks(kClockHz / hz, 2, label + "周期频率对应周期");
        if (!g)
        {
            out.cycleTicks = t.period;
            t.period /= P;
            require(t.period >= 2, "每周期 STEP 数过大");
            require(s.delayUs >= 0.02, "电机 1 首脉冲延迟须 ≥ 0.02 μs（用于 DIR 建立时间），建议 ≥ 100 μs");
        }
        t.width = ticks(s.widthUs * kTicksPerUs, 1, label + "宽度");
        require(t.width < t.period, label + "宽度须小于脉冲周期");
        double delay = s.delayUs + ((g == 4 || g == 6) ? ch[g - 1].delayUs : 0);
        t.delay = ticks(delay * kTicksPerUs, 0, label + "首脉冲延迟");
        t.activeLow = s.activeLow;
        b[0] |= 1 << g;
        if (t.activeLow)
            b[2] |= 1 << g;
        if (!g)
        {
            uint64_t occupied = uint64_t(P - 1) * t.period + t.width;
            require(t.delay + occupied <= out.cycleTicks, label + "延迟与组内脉冲跨周期");
            out.groupGap = out.cycleTicks - occupied;
            out.scanDuration = occupied;
            put(b, 7, std::min<uint64_t>(t.delay, 5000u));
        }
        else
            require(uint64_t(t.delay) + t.width <= t.period, label + "延迟与宽度之和跨周期");
    }
    out.baseCycleTicks = sw.motor ? out.cycleTicks : a[7].period;
    for (int q : {4, 6})
        if (a[q].period)
        {
            if (!sw.motor && !sw.daq && (!out.baseCycleTicks || a[q].period < out.baseCycleTicks))
                out.baseCycleTicks = a[q].period;
        }
    const uint64_t base = out.baseCycleTicks;
    for (int g : {3, 4, 5, 6, 7})
        if (a[g].period && a[g].period != base)
            out.asyncRates = true;

    auto &B = out.warmupBoundaryTicks;
    if (c.waitsForLaser() && c.warmup.enabled)
    {
        double w = c.warmup.seconds;
        require(std::isfinite(w) && w > 0 && w <= 3600, "预热时间须大于 0 且不超过 3600 s");
        // First active laser CLK fits uint32. W <= 180 billion ticks leaves alignment headroom.
        out.laserRefTick = a[3].period ? a[3].delay : a[5].delay;
        if (a[5].period)
            out.laserRefTick = std::min(out.laserRefTick, a[5].delay);
        out.warmupRequestedTicks = std::max<uint64_t>(1, uint64_t(std::ceil(w * kClockHz)));
        uint64_t minimum = out.laserRefTick + out.warmupRequestedTicks;
        B = ((minimum + base - 1) / base) * base;
        for (int g : {0, 7})
            if (a[g].period)
                a[g].delay += B;
    }
    uint64_t G = N ? 1 + (uint64_t(N) - 1) / P : 1;
    require(B <= INT64_MAX && G <= (uint64_t(INT64_MAX) - B) / base, "计划运行时长超出 64 位非负时钟范围");
    out.sequenceEnd = B + G * base;
    if (N)
    {
        out.groups = G;
        if (sw.motor)
        {
            out.scanDuration = (G - 1) * base + uint64_t((N - 1) % P) * a[0].period + a[0].width;
            a[0].count = N;
        }
        auto tail = [&](int g) { return uint64_t(a[g].delay) + a[g].width; };
        for (int g : {3, 4, 5, 6, 7})
            if (a[g].period)
            {
                uint64_t end = tail(g);
                int ext = g % 2 ? g : g - 1;
                if (g != 7 && a[ext].period == a[ext + 1].period)
                    end = std::max(tail(ext), tail(ext + 1));
                require(end <= out.sequenceEnd,
                        std::string(names[g]) + " 通道首脉冲超出本轮截止时间，无法输出完整脉冲");
                uint64_t count = 1 + (out.sequenceEnd - end) / a[g].period;
                require(count <= UINT32_MAX, std::string(names[g]) + " 计数溢出");
                if (g != 7)
                    require(out.edge(g, count - 1) >= B, std::string(names[g]) + " 正式窗口内无完整脉冲");
                a[g].count = uint32_t(count);
            }
    }
    for (int g : visible)
    {
        int i = 11 + 16 * g;
        auto &t = a[g];
        put(b, i, t.period);
        put(b, i + 4, t.width);
        put(b, i + 8, t.delay);
        put(b, i + 12, t.count);
    }
    for (int i = 139; i < 251; i += 28)
        b[i + 4] = b[i + 16] = 1;
    put(b, 139, a[0].delay >> 32);
    put(b, 223, a[7].delay >> 32);
    out.aux.resize(13);
    out.motion.resize(sw.motor ? 62 : 54);
    out.start.resize(4);
    for (auto p : {&out.aux, &out.motion, &out.start})
        put(*p, 0, id);
    auto &m = out.motion;
    m[4] = 255;
    m[17] = 1;
    put(m, 38, out.scanDuration, 8);
    put(m, 46, out.sequenceEnd, 8);
    if (sw.motor)
    {
        put(m, 54, P);
        put(m, 58, out.groupGap);
    }
    else
        m[37] = 255;
    return out;
}
Bytes frame(uint8_t cmd, const Bytes &payload)
{
    require(payload.size() <= 255, "载荷过长");
    Bytes b{0x55, cmd, uint8_t(payload.size())};
    b.insert(b.end(), payload.begin(), payload.end());
    b.push_back(uint8_t(std::accumulate(b.begin(), b.end(), 0)));
    return b;
}
Rejected::Rejected(uint8_t cmd, uint8_t reason)
    : std::runtime_error("REJECT cmd=" + std::to_string(cmd) + " reason=" + std::to_string(reason)),
      cmd(cmd), reason(reason)
{
}
Status check(uint8_t cmd, const Bytes &r)
{
    require(r.size() >= 4 && r[0] == 0x55 && r.size() == size_t(r[2]) + 4 &&
                uint8_t(std::accumulate(r.begin(), r.end() - 1, 0)) == r.back(),
            "应答长度或校验错误");
    Bytes b(r.begin() + 3, r.end() - 1);
    if (r[1] == 0xaf)
    {
        require(b.size() == 2 && b[0] == cmd, "REJECT 格式或命令不匹配");
        throw Rejected(cmd, b[1]);
    }
    Status s;
    if (cmd == 0x20)
        require(r[1] == 0xb8 && b.size() == 14 && (b[5] == 7 || b[5] == 8) &&
                    b == Bytes{'P', 'A', 'F', '8', 6, b[5], 0x80, 0xf0, 0xfa, 2, 1, 8, 3, 255},
                "版本不匹配，需要 PAF8 v6.7 或 v6.8");
    else if (cmd == 0x24)
    {
        require(r[1] == 0xb9 && b.size() == 39 && b[0] <= 4 && b[2] <= 1, "STATUS 格式错误");
        s = {b[0], b[1], bool(b[2]), get(b, 3), {}};
        for (int g = 0; g < 8; g++)
            s.counts[g] = get(b, 7 + 4 * g);
    }
    else
        require(r[1] == 0xa0 && b == Bytes{cmd}, "ACK 不匹配");
    return s;
}
CapsInfo checkCaps(const Bytes &response)
{
    check(0x20, response);
    return {response[7], response[8]};
}
} // namespace Paf8Protocol
} // namespace paf8
