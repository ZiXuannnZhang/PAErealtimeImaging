#pragma once
#include "Paf8Protocol.h"
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>

namespace paf8
{
struct SerialPortInfo
{
    std::string port, description;
};
struct PortEnumResult
{
    bool ok = true;
    std::vector<SerialPortInfo> ports;
    std::string error;
};
std::string normalizeComPort(const std::string &);
std::vector<SerialPortInfo> mergeSerialPorts(const std::vector<SerialPortInfo> &, const std::vector<std::string> &);
PortEnumResult enumerateSerialPorts();

struct ReadTimeoutCache
{
    uint32_t milliseconds = 0;
    template<class Setter> void apply(uint32_t ms, Setter set)
    {
        if (ms == milliseconds)
            return;
        set(ms); // Throws on failure. Only cache a confirmed setting.
        milliseconds = ms;
    }
};

class SerialTransport
{
  public:
    virtual ~SerialTransport() = default;
    virtual void beforeStart() {}
    virtual void open(const std::string &port) = 0;
    virtual void close() = 0;
    virtual Bytes exchangeWithTimeout(const Bytes &frame, const std::atomic<bool> &cancel,
                                      std::chrono::milliseconds) { return exchange(frame, cancel); }
    virtual Bytes exchange(const Bytes &frame, const std::atomic<bool> &cancel) = 0;
};

class Win32SerialTransport final : public SerialTransport
{
  public:
    Win32SerialTransport() = default;
    Win32SerialTransport(const Win32SerialTransport &) = delete;
    Win32SerialTransport &operator=(const Win32SerialTransport &) = delete;
    ~Win32SerialTransport() override
    {
        close();
    }
    void open(const std::string &port) override;
    void close() override;
    Bytes exchange(const Bytes &, const std::atomic<bool> &) override;
    Bytes exchangeWithTimeout(const Bytes &, const std::atomic<bool> &, std::chrono::milliseconds) override;

  private:
    ReadTimeoutCache timeout_;
    void applyReadTimeout(uint32_t);
    void *handle_ = nullptr;
};

// Deterministic clock; no connection to physical ports. Faults apply to the
// next exchange for a command, after its first byte has been recorded.
class SimulatedPaf8Firmware final : public SerialTransport
{
  public:
    void open(const std::string &port) override;
    void close() override;
    Bytes exchange(const Bytes &, const std::atomic<bool> &) override;
    Bytes exchangeWithTimeout(const Bytes &, const std::atomic<bool> &, std::chrono::milliseconds) override;
    void setStopDrainBusyReplies(int count) {
        std::lock_guard guard(mutex_);
        nextDrain_ = count;
    }
    std::atomic<bool> buzzerAlertOnly{false};
    std::atomic<uint8_t> minorVersion{7};
    std::atomic<bool> offline{false}, busy{false}, wrongVersion{false};
    void advance(uint64_t ticks);
    std::vector<uint64_t> edges(int slot);
    void setStatus(Status);
    Status status();
    std::vector<Bytes> frames();
    int opens();
    bool isOpen();
    std::string port();
    void delayNext(int cmd, int ms);
    void dropNext(int cmd);
    void shortenNext(int cmd);
    void rejectNext(int cmd, int reason);
    std::chrono::steady_clock::time_point lastStop();

  private:
    struct Lane
    {
        uint32_t period = 0, width = 0, count = 0;
        uint64_t delay = 0;
        uint32_t remaining = 0, groupLeft = 0;
        uint64_t next = 0;
        bool enabled = false, active = false, high = false;
        std::vector<uint64_t> rises;
    };
    struct Injection
    {
        int delayMs = 0, reason = 0;
        bool drop = false, shorten = false;
    };
    Bytes respond(uint8_t cmd, const Bytes &payload);
    void advanceLocked(uint64_t ticks);

    std::mutex mutex_;
    std::array<Lane, 8> lanes_{};
    std::map<int, Injection> faults_;
    std::vector<Bytes> frames_;
    std::chrono::steady_clock::time_point lastStop_{};
    Status status_{};
    std::string port_;
    bool draining_ = false;
    int nextDrain_ = 0, drain_ = 0;
    int opens_ = 0;
    bool open_ = false, motionReady_ = false;
    uint64_t now_ = 0, end_ = 0;
    uint32_t groupSize_ = 0, groupGap_ = 0, setup_ = 0;
};
} // namespace paf8
