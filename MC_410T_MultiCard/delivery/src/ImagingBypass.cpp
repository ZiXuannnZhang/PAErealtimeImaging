#include "ImagingBypass.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace {
using Clock = std::chrono::steady_clock;
std::uint64_t elapsedNs(Clock::time_point begin)
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count());
}
}

const char *imagingSubmitResultName(ImagingSubmitResult result) noexcept
{
    switch (result) {
    case ImagingSubmitResult::Accepted: return "Accepted";
    case ImagingSubmitResult::Disabled: return "Disabled";
    case ImagingSubmitResult::QueueFull: return "QueueFull";
    case ImagingSubmitResult::QueueBusy: return "QueueBusy";
    case ImagingSubmitResult::Stopping: return "Stopping";
    case ImagingSubmitResult::InvalidFrame: return "InvalidFrame";
    case ImagingSubmitResult::StaleSession: return "StaleSession";
    case ImagingSubmitResult::ServiceNotReady: return "ServiceNotReady";
    case ImagingSubmitResult::CallbackFailed: return "CallbackFailed";
    }
    return "InvalidFrame";
}

ImagingBypass::ImagingBypass(std::size_t capacity)
    : capacity_(std::max<std::size_t>(1, capacity)), queue_(capacity_)
{
}

ImagingBypass::~ImagingBypass()
{
    stop();
}

void ImagingBypass::setConsumer(Consumer consumer)
{
    auto next = consumer ? std::make_shared<const Consumer>(std::move(consumer)) : nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    consumer_.swap(next);
}

void ImagingBypass::setEnabledChannels(const std::array<bool, 8> &channels)
{
    std::lock_guard<std::mutex> lock(mutex_);
    enabledChannels_ = channels;
    std::uint32_t mask = 0;
    for (std::size_t i = 0; i < channels.size(); ++i)
        if (channels[i]) mask |= (1u << i);
    auto gate = gate_.load(std::memory_order_relaxed);
    while (!gate_.compare_exchange_weak(gate, (gate & ~kChannels) | mask,
                                        std::memory_order_release, std::memory_order_relaxed)) {}
}

void ImagingBypass::setEnabled(bool enabled) noexcept
{
    if (enabled) gate_.fetch_or(kEnabled, std::memory_order_release);
    else gate_.fetch_and(~kEnabled, std::memory_order_release);
}

void ImagingBypass::setServiceReady(bool ready)
{
    if (ready) gate_.fetch_or(kReady, std::memory_order_release);
    else {
        gate_.fetch_and(~kReady, std::memory_order_release);
        clear(ImagingSubmitResult::ServiceNotReady);
    }
}

void ImagingBypass::beginSession(std::uint64_t session)
{
    std::lock_guard<std::mutex> lock(mutex_);
    clearLocked(ImagingSubmitResult::StaleSession);
    observedSlotMask_.store(0, std::memory_order_relaxed);
    activeSession_.store(session, std::memory_order_release);
}

void ImagingBypass::start()
{
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) return;
    stopping_.store(false, std::memory_order_release);
    try {
        worker_ = std::thread(&ImagingBypass::workerLoop, this);
    } catch (...) {
        stopping_.store(true, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        throw;
    }
}

void ImagingBypass::stop()
{
    if (!running_.exchange(false)) return;
    stopping_.store(true, std::memory_order_release);
    clear(ImagingSubmitResult::Stopping);
    ready_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ImagingBypass::clear(ImagingSubmitResult reason)
{
    std::lock_guard<std::mutex> lock(mutex_);
    clearLocked(reason);
}

void ImagingBypass::clearLocked(ImagingSubmitResult reason)
{
    const auto discarded = size_;
    while (size_ != 0) {
        queue_[head_] = {};
        head_ = (head_ + 1) % capacity_;
        --size_;
    }
    depth_.store(0, std::memory_order_relaxed);
    if (discarded) {
        droppedOnClear_.fetch_add(discarded, std::memory_order_relaxed);
        if (reason == ImagingSubmitResult::Disabled) disabledClear_.fetch_add(discarded);
        else countDrop(reason, discarded);
    }
}

ImagingSubmitResult ImagingBypass::tryPush(const TriggerGroupConstPtr &frame) noexcept
{
    const auto begin = Clock::now();
    attempts_.fetch_add(1, std::memory_order_relaxed);
    auto finish = [this, begin](ImagingSubmitResult result) {
        updateMax(maxSubmitNs_, elapsedNs(begin));
        if (result != ImagingSubmitResult::Accepted) countDrop(result);
        return result;
    };
    auto disabled = [this, begin, &frame](std::atomic<std::uint64_t>& reason,
                                         InputDecision& sample, std::uint32_t gate) {
        {
            // The last rejection may predate the snapshot's active session.
            // Keep the source identity with the gate that rejected it.
            const std::lock_guard<std::mutex> lock(decisionMutex_);
            sample = {frame->cardId, gate & kChannels, bool(gate & kEnabled), bool(gate & kReady),
                      frame->measurementSession, frame->roundGeneration};
            reason.fetch_add(1, std::memory_order_relaxed);
        }
        updateMax(maxSubmitNs_, elapsedNs(begin));
        return ImagingSubmitResult::Disabled;
    };
    if (!frame || !frame->isComplete || frame->cardId < 0
        || frame->sampleCount <= 0 || frame->freqA.empty() || frame->freqB.empty())
        return finish(ImagingSubmitResult::InvalidFrame);
    if (stopping_.load(std::memory_order_acquire))
        return finish(ImagingSubmitResult::Stopping);
    // Include mask-mismatched inputs in diagnostics. Only the first sighting
    // per slot needs a lock to serialize with the measurement reset.
    const auto slot = frame->cardId < 32 ? 1u << frame->cardId : 0u;
    if (slot && !(observedSlotMask_.load(std::memory_order_relaxed) & slot)) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (frame->measurementSession == activeSession_.load())
            observedSlotMask_.fetch_or(slot, std::memory_order_relaxed);
    }
    auto gate = gate_.load(std::memory_order_acquire);
    if (!(gate & kEnabled)) return disabled(disabledGlobal_, lastGlobal_, gate);
    if (frame->cardId >= 4) return disabled(disabledCardRange_, lastCardRange_, gate);
    const auto source = 3u << (frame->cardId * 2);
    if (!(gate & source)) return disabled(disabledChannelMask_, lastChannelMask_, gate);
    if (!(gate & kReady)) return finish(ImagingSubmitResult::ServiceNotReady);
    std::unique_lock<std::mutex> lock(mutex_);
    // The gate may have closed while this producer was waiting for the FIFO.
    if (stopping_.load(std::memory_order_acquire))
        return finish(ImagingSubmitResult::Stopping);
    gate = gate_.load(std::memory_order_acquire);
    if (!(gate & kEnabled)) return disabled(disabledGlobal_, lastGlobal_, gate);
    if (!(gate & kReady)) return finish(ImagingSubmitResult::ServiceNotReady);
    if (!(gate & source)) return disabled(disabledChannelMask_, lastChannelMask_, gate);
    std::uint64_t active = activeSession_.load(std::memory_order_acquire);
    const std::uint64_t incoming = frame->measurementSession;
    if (incoming != 0 && active != 0 && incoming < active)
        return finish(ImagingSubmitResult::StaleSession);
    if (incoming != 0 && incoming > active) {
        clearLocked(ImagingSubmitResult::StaleSession);
        observedSlotMask_.store(slot, std::memory_order_relaxed);
        activeSession_.store(incoming, std::memory_order_release);
    }
    if (size_ == capacity_) return finish(ImagingSubmitResult::QueueFull);

    queue_[(head_ + size_) % capacity_] = Item{frame, incoming};
    ++size_;
    const auto depth = depth_.fetch_add(1, std::memory_order_relaxed) + 1;
    updateMax(peakDepth_, depth);
    accepted_.fetch_add(1, std::memory_order_relaxed);
    lock.unlock();
    ready_.notify_one();
    updateMax(maxSubmitNs_, elapsedNs(begin));
    return ImagingSubmitResult::Accepted;
}

void ImagingBypass::workerLoop() noexcept
{
    for (;;) {
        Item item;
        std::shared_ptr<const Consumer> consumer;
        std::array<bool, 8> channels{};
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] { return stopping_.load() || size_ != 0; });
            if (stopping_.load() && size_ == 0) break;
            item = std::move(queue_[head_]);
            head_ = (head_ + 1) % capacity_;
            --size_;
            depth_.fetch_sub(1, std::memory_order_relaxed);
            consumer = consumer_;
            channels = enabledChannels_;
        }
        dequeued_.fetch_add(1, std::memory_order_relaxed);
        const auto begin = Clock::now();
        if (stopping_.load(std::memory_order_acquire) || !(gate_.load(std::memory_order_acquire) & kEnabled)) {
            countDrop(stopping_.load() ? ImagingSubmitResult::Stopping : ImagingSubmitResult::Disabled);
            continue;
        }
        if (item.session != 0 && item.session != activeSession_.load(std::memory_order_acquire)) {
            countDrop(ImagingSubmitResult::StaleSession);
            continue;
        }
        if (!(gate_.load(std::memory_order_acquire) & kReady)) {
            countDrop(ImagingSubmitResult::ServiceNotReady);
            continue;
        }
        try {
            if (consumer && (*consumer)(item.frame, channels))
                processed_.fetch_add(1, std::memory_order_relaxed);
            else
                processFailed_.fetch_add(1, std::memory_order_relaxed);
        } catch (...) {
            processFailed_.fetch_add(1, std::memory_order_relaxed);
        }
        updateMax(maxWorkerNs_, elapsedNs(begin));
    }
}

void ImagingBypass::countDrop(ImagingSubmitResult result, std::uint64_t count) noexcept
{
    switch (result) {
    case ImagingSubmitResult::Disabled: disabledWorker_.fetch_add(count); break;
    case ImagingSubmitResult::QueueFull: droppedQueueFull_.fetch_add(count); break;
    case ImagingSubmitResult::QueueBusy: droppedQueueBusy_.fetch_add(count); break;
    case ImagingSubmitResult::Stopping: droppedStopping_.fetch_add(count); break;
    case ImagingSubmitResult::InvalidFrame: droppedInvalidFrame_.fetch_add(count); break;
    case ImagingSubmitResult::StaleSession: droppedStaleSession_.fetch_add(count); break;
    case ImagingSubmitResult::ServiceNotReady: droppedServiceNotReady_.fetch_add(count); break;
    case ImagingSubmitResult::CallbackFailed: droppedCallbackFailed_.fetch_add(count); break;
    case ImagingSubmitResult::Accepted: break;
    }
}

void ImagingBypass::observeBlockResult(bool submitted) noexcept
{
    blocksFormed_.fetch_add(1, std::memory_order_relaxed);
    (submitted ? blocksSubmitted_ : blocksSkipped_).fetch_add(1, std::memory_order_relaxed);
}

void ImagingBypass::observeBlockException() noexcept
{
    blocksFormed_.fetch_add(1, std::memory_order_relaxed);
    blockExceptions_.fetch_add(1, std::memory_order_relaxed);
}

void ImagingBypass::updateMax(std::atomic<std::uint64_t> &target, std::uint64_t value) noexcept
{
    auto current = target.load(std::memory_order_relaxed);
    while (value > current && !target.compare_exchange_weak(current, value, std::memory_order_relaxed)) {}
}

ImagingBypass::Snapshot ImagingBypass::snapshot() const noexcept
{
    Snapshot s;
    s.attempts=attempts_.load();s.accepted=accepted_.load();s.dequeued=dequeued_.load();
    s.processed=processed_.load();s.processFailed=processFailed_.load();
    s.blocksFormed=blocksFormed_.load();s.blocksSubmitted=blocksSubmitted_.load();
    s.blocksSkipped=blocksSkipped_.load();s.blockExceptions=blockExceptions_.load();
    {
        const std::lock_guard<std::mutex> lock(decisionMutex_);
        s.disabledGlobal = disabledGlobal_.load();
        s.disabledCardRange = disabledCardRange_.load();
        s.disabledChannelMask = disabledChannelMask_.load();
        s.lastGlobal = lastGlobal_;
        s.lastCardRange = lastCardRange_;
        s.lastChannelMask = lastChannelMask_;
    }
    s.disabledWorker=disabledWorker_.load();s.disabledClear=disabledClear_.load();
    s.droppedDisabled=s.disabledGlobal+s.disabledCardRange+s.disabledChannelMask+
                      s.disabledWorker+s.disabledClear;
    const auto gate = gate_.load(std::memory_order_acquire);
    s.configuredMask = gate & kChannels;
    s.enabled = gate & kEnabled;
    s.serviceReady = gate & kReady;
    s.observedSlotMask = observedSlotMask_.load();
    s.droppedQueueFull=droppedQueueFull_.load();
    s.droppedQueueBusy=droppedQueueBusy_.load();
    s.droppedStopping=droppedStopping_.load();s.droppedInvalidFrame=droppedInvalidFrame_.load();
    s.droppedStaleSession=droppedStaleSession_.load();
    s.droppedServiceNotReady=droppedServiceNotReady_.load();s.droppedOnClear=droppedOnClear_.load();
    s.droppedCallbackFailed=droppedCallbackFailed_.load();
    s.currentDepth=depth_.load();s.peakDepth=peakDepth_.load();
    s.maxSubmitNs=maxSubmitNs_.load();s.maxWorkerNs=maxWorkerNs_.load();
    s.activeSession=activeSession_.load();
    return s;
}
