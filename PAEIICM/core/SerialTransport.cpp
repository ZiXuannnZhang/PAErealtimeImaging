#include "SerialTransport.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>

namespace paf8
{
namespace
{
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void checkCancel(const std::atomic<bool> &cancel)
{
    if (cancel.load())
        throw std::runtime_error("操作已取消");
}

std::runtime_error serialError(const char *operation)
{
    DWORD code = GetLastError();
    return std::runtime_error(std::string(operation) + " Win32 " + std::to_string(code));
}

uint8_t sum8(const Bytes &data)
{
    return static_cast<uint8_t>(std::accumulate(data.begin(), data.end(), 0u));
}

Bytes reply(uint8_t cmd, const Bytes &payload)
{
    Bytes data{0x55, cmd, static_cast<uint8_t>(payload.size())};
    data.insert(data.end(), payload.begin(), payload.end());
    data.push_back(sum8(data));
    return data;
}

uint64_t word(const Bytes &data, int offset, int width = 4)
{
    uint64_t result = 0;
    for (int i = 0; i < width; ++i)
        result |= uint64_t(data.at(offset + i)) << (8 * i);
    return result;
}

void appendWord(Bytes &data, uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        data.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
} // namespace

namespace
{
std::string trim(const std::string &s)
{
    constexpr auto space = " \r\n\t\v\f";
    auto first = s.find_first_not_of(space);
    return first == s.npos ? "" : s.substr(first, s.find_last_not_of(space) - first + 1);
}

std::string utf8(const wchar_t *s)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (!n)
        return {};
    std::string result(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, result.data(), n, nullptr, nullptr);
    result.pop_back();
    return result;
}

bool setupPorts(std::vector<SerialPortInfo> &ports)
{
    auto devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE)
        return false;
    SP_DEVINFO_DATA info{};
    info.cbSize = sizeof(info);
    bool ok = true;
    for (DWORD i = 0; ; ++i)
    {
        if (!SetupDiEnumDeviceInfo(devices, i, &info))
        {
            ok = ok && GetLastError() == ERROR_NO_MORE_ITEMS;
            break;
        }
        auto key = SetupDiOpenDevRegKey(devices, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE)
        {
            ok = false;
            continue;
        }
        wchar_t name[256]{};
        DWORD type = 0, size = sizeof(name) - sizeof(wchar_t);
        auto rc = RegQueryValueExW(key, L"PortName", nullptr, &type, reinterpret_cast<BYTE *>(name), &size);
        RegCloseKey(key);
        if (rc != ERROR_SUCCESS || type != REG_SZ)
        {
            if (rc != ERROR_FILE_NOT_FOUND)
                ok = false;
            continue;
        }
        auto property = [&](DWORD id) -> std::string {
            DWORD bytes = 0;
            SetupDiGetDeviceRegistryPropertyW(devices, &info, id, nullptr, nullptr, 0, &bytes);
            std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1);
            if (bytes && SetupDiGetDeviceRegistryPropertyW(devices, &info, id, nullptr,
                    reinterpret_cast<BYTE *>(buffer.data()), bytes, nullptr))
                return utf8(buffer.data());
            return {};
        };
        auto label = property(SPDRP_FRIENDLYNAME);
        ports.push_back({utf8(name), label.empty() ? property(SPDRP_DEVICEDESC) : label});
    }
    SetupDiDestroyDeviceInfoList(devices);
    return ok;
}

bool registryPorts(std::vector<std::string> &ports)
{
    HKEY key;
    auto rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_QUERY_VALUE, &key);
    if (rc != ERROR_SUCCESS)
        return rc == ERROR_FILE_NOT_FOUND;
    for (DWORD i = 0; ; ++i)
    {
        wchar_t name[16384], data[256]{};
        DWORD chars = 16384, bytes = sizeof(data) - sizeof(wchar_t), type = 0;
        rc = RegEnumValueW(key, i, name, &chars, nullptr, &type, reinterpret_cast<BYTE *>(data), &bytes);
        if (rc != ERROR_SUCCESS)
            break;
        if (type == REG_SZ)
            ports.push_back(utf8(data));
    }
    RegCloseKey(key);
    return rc == ERROR_NO_MORE_ITEMS;
}
} // namespace

std::string normalizeComPort(const std::string &raw)
{
    auto port = trim(raw);
    if (port.size() < 4 || _strnicmp(port.c_str(), "COM", 3) || port[3] == '0' ||
        port.find_first_not_of("0123456789", 3) != std::string::npos)
        return {};
    return "COM" + port.substr(3);
}

std::vector<SerialPortInfo> mergeSerialPorts(const std::vector<SerialPortInfo> &devices,
                                              const std::vector<std::string> &registry)
{
    auto less = [](const std::string &a, const std::string &b) {
        return a.size() == b.size() ? a < b : a.size() < b.size();
    };
    std::map<std::string, std::string, decltype(less)> merged(less);
    for (auto &raw : registry)
        if (auto port = normalizeComPort(raw); !port.empty())
            merged.try_emplace(port);
    for (auto &device : devices)
    {
        auto port = normalizeComPort(device.port);
        if (port.empty() || !merged[port].empty())
            continue;
        auto label = trim(device.description);
        auto pos = label.rfind('(');
        if (pos != label.npos && label.back() == ')' &&
            normalizeComPort(label.substr(pos + 1, label.size() - pos - 2)) == port)
            label = trim(label.substr(0, pos));
        merged[port] = label;
    }
    std::vector<SerialPortInfo> result;
    for (auto &[port, label] : merged)
        result.push_back({port, label});
    return result;
}

PortEnumResult enumerateSerialPorts()
{
    std::vector<SerialPortInfo> devices;
    std::vector<std::string> registry;
    bool setupOk = setupPorts(devices);
    if (!registryPorts(registry) && !setupOk)
        return {false, {}, "SetupAPI 与 SERIALCOMM 均不可用"};
    return {true, mergeSerialPorts(devices, registry), {}};
}

void Win32SerialTransport::open(const std::string &raw)
{
    close();
    auto port = normalizeComPort(raw);
    if (port.empty())
        throw std::runtime_error("串口名无效，请输入 COM 端口");
    HANDLE h =
        CreateFileA(("\\\\.\\" + port).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        throw serialError("打开串口失败");
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    dcb.BaudRate = CBR_115200;
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    COMMTIMEOUTS timeouts{20, 0, 20, 0, 100};
    if (!SetCommState(h, &dcb) || !SetCommTimeouts(h, &timeouts) || !PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR))
    {
        auto error = serialError("设置串口失败");
        CloseHandle(h);
        throw error;
    }
    handle_ = h;
    timeout_.milliseconds = 20;
}

void Win32SerialTransport::close()
{
    if (handle_)
        CloseHandle(handle_);
    handle_ = nullptr;
    timeout_.milliseconds = 0;
}

void Win32SerialTransport::applyReadTimeout(uint32_t ms)
{
    timeout_.apply(ms, [this](uint32_t value) {
        COMMTIMEOUTS t{20, 0, value, 0, 100};
        if (!SetCommTimeouts(handle_, &t))
            throw serialError("设置串口读超时失败");
    });
}

Bytes Win32SerialTransport::exchange(const Bytes &frame, const std::atomic<bool> &cancel)
{
    return exchangeWithTimeout(frame, cancel, 900ms);
}

Bytes Win32SerialTransport::exchangeWithTimeout(const Bytes &frame, const std::atomic<bool> &cancel,
                                      std::chrono::milliseconds timeout)
{
    timeout = std::clamp(timeout, 20ms, 900ms);
    const auto deadline = Clock::now() + timeout;
    if (!handle_)
        throw std::runtime_error("串口未打开");
    applyReadTimeout(20);
    if (!PurgeComm(handle_, PURGE_RXCLEAR))
        throw serialError("清空接收缓存失败");
    DWORD n = 0;
    checkCancel(cancel);
    if (!WriteFile(handle_, frame.data(), static_cast<DWORD>(frame.size()), &n, nullptr))
        throw serialError("串口写入失败");
    if (n != frame.size())
        throw std::runtime_error("串口写入不完整");
    Bytes result;
    while (Clock::now() < deadline)
    {
        checkCancel(cancel);
        uint8_t buf[259];
        const auto needed = result.size() < 3 ? 3u : 4u + result[2];
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0)
            break;
        if (remaining < 20)
            applyReadTimeout(static_cast<uint32_t>(remaining));
        if (!ReadFile(handle_, buf, static_cast<DWORD>(needed - result.size()), &n, nullptr))
            throw serialError("串口读取失败");
        checkCancel(cancel);
        if (Clock::now() > deadline)
            break;
        for (DWORD i = 0; i < n; ++i)
        {
            if (!result.empty() || buf[i] == 0x55)
                result.push_back(buf[i]);
        }
        if (result.size() >= 4 && result.size() == 4u + result[2])
            return result;
    }
    throw std::runtime_error("串口应答超时");
}

void SimulatedPaf8Firmware::open(const std::string &port)
{
    std::lock_guard guard(mutex_);
    ++opens_;
    if (offline || busy || open_)
        throw std::runtime_error("模拟端口不可用");
    port_ = port;
    open_ = true;
}

void SimulatedPaf8Firmware::close()
{
    std::lock_guard guard(mutex_);
    open_ = false;
}

Bytes SimulatedPaf8Firmware::exchange(const Bytes &frame, const std::atomic<bool> &cancel)
{
    return exchangeWithTimeout(frame, cancel, 900ms);
}

Bytes SimulatedPaf8Firmware::exchangeWithTimeout(const Bytes &frame, const std::atomic<bool> &cancel,
                                      std::chrono::milliseconds timeout)
{
    timeout = std::clamp(timeout, 20ms, 900ms);
    if (frame.size() < 4 || frame[0] != 0x55 || frame.size() != 4u + frame[2])
        throw std::runtime_error("模拟串口帧格式错误");
    const uint8_t cmd = frame[1];
    Injection injection;
    Bytes result;
    {
        std::lock_guard guard(mutex_);
        checkCancel(cancel);
        if (!open_ || offline)
            throw std::runtime_error("模拟串口已断开");
        if (cmd == 0x23)
            lastStop_ = Clock::now();
        frames_.push_back(frame);
        if (auto it = faults_.find(cmd); it != faults_.end())
        {
            injection = it->second;
            faults_.erase(it);
        }
        if (sum8(Bytes(frame.begin(), frame.end() - 1)) != frame.back())
            injection.reason = 1;
        result = injection.reason ? reply(0xAF, {cmd, static_cast<uint8_t>(injection.reason)})
                                  : respond(cmd, Bytes(frame.begin() + 3, frame.end() - 1));
    }
    // Execute before simulating a lost ACK. Never hold the model lock while
    // waiting: the test can unplug the board or request a concurrent stop.
    auto duration = std::chrono::milliseconds(injection.delayMs);
    if (injection.drop || duration > timeout)
        duration = timeout;
    const auto deadline = Clock::now() + duration;
    while (Clock::now() < deadline)
    {
        checkCancel(cancel);
        if (offline)
            throw std::runtime_error("模拟串口已断开");
        std::this_thread::sleep_for(1ms);
    }
    checkCancel(cancel);
    if (duration == timeout)
        throw std::runtime_error("模拟应答超时");
    if (injection.shorten)
    {
        result.resize(result.size() - 2);
        --result[2];
        result.push_back(sum8(result));
    }
    return result;
}

// Decode the single-motor subset directly from the wire. As in paf8_core.sv,
// validate the entire candidate before changing any live channel registers.
Bytes SimulatedPaf8Firmware::respond(uint8_t cmd, const Bytes &p)
{
    auto reject = [cmd](uint8_t reason) { return reply(0xAF, {cmd, reason}); };
    switch (cmd)
    {
    case 0x20:
        if (!p.empty())
            return reject(2);
        return reply(0xB8, {'P', 'A', 'F', '8', 6, static_cast<uint8_t>(wrongVersion ? 6 : minorVersion.load()), 0x80, 0xF0, 0xFA, 0x02,
                            1, 8, 3, 255});
    case 0x27:
        if (minorVersion < 8)
            return reject(3);
        if (p.size() != 1)
            return reject(2);
        if (p.front() > 1)
            return reject(5);
        buzzerAlertOnly = p.front() != 0;
        break;
    case 0x24: {
        if (!p.empty())
            return reject(2);
        if (drain_ > 0) {
            status_.quiescent = false;
            --drain_;
        } else if (drain_ == 0 && !status_.state && !status_.fault && draining_) {
            status_.quiescent = true;
            draining_ = false;
        }
        Bytes data{status_.state, status_.fault, static_cast<uint8_t>(status_.quiescent)};
        appendWord(data, status_.runId);
        for (auto count : status_.counts)
            appendWord(data, count);
        return reply(0xB9, data);
    }
    case 0x23:
        if (!p.empty())
            return reject(2);
        status_.state = status_.fault = 0;
        drain_ = nextDrain_;
        nextDrain_ = 0;
        draining_ = drain_ > 0;
        status_.quiescent = !draining_;
        for (auto &lane : lanes_)
            lane.active = lane.high = false;
        break;
    case 0x21: {
        if (p.size() != 251)
            return reject(2);
        if (!status_.quiescent || status_.state == 4)
            return reject(4);
        const auto mask = p[0];
        if (!mask || p[1] >= 8 || !word(p, 3) || ((mask & 0x10) && !(mask & 8)) ||
            ((mask & 0x40) && !(mask & 0x20)))
            return reject(5);
        std::array<Lane, 8> candidate{};
        for (int i = 0; i < 8; ++i)
        {
            auto &lane = candidate[i];
            lane.enabled = mask & (1 << i);
            const int offset = 11 + i * 16;
            lane.period = word(p, offset);
            lane.width = word(p, offset + 4);
            lane.delay = word(p, offset + 8);
            if (i < 3 || i == 7)
                lane.delay |= word(p, 139 + 28 * (i == 7 ? 3 : i)) << 32;
            lane.count = word(p, offset + 12);
            if (lane.enabled &&
                (lane.period < 2 || !lane.width || lane.width >= lane.period || (i < 3 && lane.delay < word(p, 7))))
                return reject(5);
        }
        for (int e = 139; e < 251; e += 28)
        {
            if (word(p, e + 4) != 1 || word(p, e + 8, 8) || word(p, e + 16) != 1 || word(p, e + 20, 8))
                return reject(5);
        }
        lanes_ = std::move(candidate);
        status_.state = 1;
        status_.runId = word(p, 3);
        setup_ = word(p, 7);
        motionReady_ = false;
        break;
    }
    case 0x26:
        if (p.size() != 13)
            return reject(2);
        if (status_.state != 1 || motionReady_)
            return reject(4);
        if (word(p, 0) != status_.runId || p[4] || word(p, 5, 8))
            return reject(5);
        break;
    case 0x25:
        if (p.size() != 54 && p.size() != 62 && p.size() != 46 && p.size() != 78)
            return reject(2);
        if (status_.state != 1)
            return reject(4);
        if (word(p, 0) != status_.runId || p[4] != 255 ||
            (p.size() >= 54 && (!word(p, 46, 8) || (p[53] & 128))))
            return reject(5);
        if (p[37] == 255)
        {
            if (minorVersion != 8 || p.size() != 54 || lanes_[0].enabled || lanes_[1].enabled || lanes_[2].enabled)
                return reject(5);
            groupSize_ = groupGap_ = 0;
        }
        else
        {
            // Single-axis host subset, no return movement.
            if (p.size() != 62 || word(p, 5, 8) || word(p, 13) || word(p, 17) != 1 ||
                word(p, 21, 8) || word(p, 29, 8) || p[37] || !setup_ || !lanes_[0].enabled || lanes_[0].delay < setup_ ||
                !word(p, 38, 8) || !word(p, 54) || !word(p, 58))
                return reject(5);
            groupSize_ = word(p, 54);
            groupGap_ = word(p, 58);
        }
        end_ = word(p, 46, 8);
        motionReady_ = true;
        break;
    case 0x22:
        if (p.size() != 4)
            return reject(2);
        if (status_.state != 1 || !motionReady_)
            return reject(4);
        if (word(p, 0) != status_.runId)
            return reject(6);
        status_.state = 2;
        status_.quiescent = false;
        status_.counts.fill(0);
        now_ = 0;
        for (auto &lane : lanes_)
        {
            lane.active = lane.enabled;
            lane.high = false;
            lane.remaining = lane.count;
            lane.groupLeft = groupSize_;
            lane.next = lane.delay;
            lane.rises.clear();
        }
        advanceLocked(0);
        break;
    default:
        return reject(3);
    }
    return reply(0xA0, {cmd});
}

// Event countdowns from paf8_channel.sv. Only active/falling edges matter,
// so skip clocks that merely decrement the hardware's wait register.
void SimulatedPaf8Firmware::advanceLocked(uint64_t ticks)
{
    if (status_.state != 2)
        return;
    if (UINT64_MAX - now_ < ticks)
        throw std::overflow_error("模拟时钟溢出");
    now_ += ticks;
    bool anyBusy = false;
    for (size_t i = 0; i < lanes_.size(); ++i)
    {
        auto &lane = lanes_[i];
        while (lane.active && lane.next <= now_)
        {
            if (!lane.high)
            {
                if (lane.rises.size() < 65536)
                    lane.rises.push_back(lane.next);
                if (status_.counts[i] != UINT32_MAX)
                    ++status_.counts[i];
                if (lane.count)
                    --lane.remaining;
                if (i == 0)
                    --lane.groupLeft;
                lane.high = true;
                lane.next += lane.width;
            }
            else
            {
                lane.high = false;
                if (lane.count && !lane.remaining)
                {
                    lane.active = false;
                }
                else if (i == 0 && !lane.groupLeft)
                {
                    lane.groupLeft = groupSize_;
                    lane.next += groupGap_;
                }
                else
                {
                    lane.next += lane.period - lane.width;
                }
            }
        }
        anyBusy |= lane.active;
    }
    if (!anyBusy && now_ >= end_)
    {
        status_.state = 3;
        status_.quiescent = true;
    }
}

void SimulatedPaf8Firmware::advance(uint64_t ticks)
{
    std::lock_guard guard(mutex_);
    advanceLocked(ticks);
}

std::vector<uint64_t> SimulatedPaf8Firmware::edges(int slot)
{
    std::lock_guard guard(mutex_);
    return lanes_.at(slot).rises;
}

void SimulatedPaf8Firmware::setStatus(Status s)
{
    std::lock_guard guard(mutex_);
    status_ = s;
}

Status SimulatedPaf8Firmware::status()
{
    std::lock_guard guard(mutex_);
    return status_;
}

std::vector<Bytes> SimulatedPaf8Firmware::frames()
{
    std::lock_guard guard(mutex_);
    return frames_;
}

int SimulatedPaf8Firmware::opens()
{
    std::lock_guard guard(mutex_);
    return opens_;
}

bool SimulatedPaf8Firmware::isOpen()
{
    std::lock_guard guard(mutex_);
    return open_;
}

std::string SimulatedPaf8Firmware::port()
{
    std::lock_guard guard(mutex_);
    return port_;
}

Clock::time_point SimulatedPaf8Firmware::lastStop()
{
    std::lock_guard guard(mutex_);
    return lastStop_;
}

void SimulatedPaf8Firmware::delayNext(int cmd, int ms)
{
    std::lock_guard guard(mutex_);
    faults_[cmd].delayMs = ms;
}

void SimulatedPaf8Firmware::dropNext(int cmd)
{
    std::lock_guard guard(mutex_);
    faults_[cmd].drop = true;
}

void SimulatedPaf8Firmware::shortenNext(int cmd)
{
    std::lock_guard guard(mutex_);
    faults_[cmd].shorten = true;
}

void SimulatedPaf8Firmware::rejectNext(int cmd, int reason)
{
    std::lock_guard guard(mutex_);
    faults_[cmd].reason = reason;
}
} // namespace paf8
