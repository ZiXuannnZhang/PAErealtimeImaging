#include "RingVideoRecorder.h"

#include <QDateTime>
#include <QDir>
#include <QFile>

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Round = paimage::RoundIdentity;

struct VideoFailure {
    QString message;
};

QString systemError(const QString& operation, unsigned long code)
{
    return QStringLiteral("%1 (0x%2)").arg(operation).arg(code, 8, 16, QLatin1Char('0'));
}

void checkHr(HRESULT hr, const char* operation)
{
    if (FAILED(hr))
        throw VideoFailure{systemError(QString::fromLatin1(operation), static_cast<DWORD>(hr))};
}

struct FreeLibraryHandle {
    void operator()(HMODULE module) const { FreeLibrary(module); }
};
using Library = std::unique_ptr<std::remove_pointer_t<HMODULE>, FreeLibraryHandle>;

Library loadSystemLibrary(const wchar_t* fileName)
{
    wchar_t systemPath[MAX_PATH];
    const auto length = GetSystemDirectoryW(systemPath, MAX_PATH);
    if (!length || length >= MAX_PATH)
        throw VideoFailure{QStringLiteral("GetSystemDirectoryW")};
    const auto path = QString::fromWCharArray(systemPath, length)
                    + QLatin1Char('\\') + QString::fromWCharArray(fileName);
    Library library(LoadLibraryW(reinterpret_cast<LPCWSTR>(path.utf16())));
    if (!library) {
        const auto error = GetLastError();
        throw VideoFailure{systemError(QStringLiteral("LoadLibraryW %1").arg(path), error)};
    }
    return library;
}

template<typename Function>
Function resolve(const Library& library, const char* name)
{
    const auto address = GetProcAddress(library.get(), name);
    if (!address) {
        const auto error = GetLastError();
        throw VideoFailure{systemError(QStringLiteral("GetProcAddress %1").arg(QString::fromLatin1(name)),
                                       error)};
    }
    return reinterpret_cast<Function>(address);
}

struct MediaFoundation {
    Library ole, platform, readWrite;
    decltype(&CoUninitialize) coUninitialize = nullptr;
    decltype(&MFShutdown) shutdown = nullptr;
    decltype(&MFCreateAttributes) attributes = nullptr;
    decltype(&MFCreateMediaType) mediaType = nullptr;
    decltype(&MFCreateMemoryBuffer) buffer = nullptr;
    decltype(&MFCreateSample) sample = nullptr;
    decltype(&MFCreateSinkWriterFromURL) writer = nullptr;
    bool comStarted = false;
    bool mfStarted = false;

    void start(bool simulateMissingMf)
    {
        platform = loadSystemLibrary(simulateMissingMf ? L"ring-video-test-missing-mfplat.dll" : L"mfplat.dll");
        readWrite = loadSystemLibrary(L"mfreadwrite.dll");
        ole = loadSystemLibrary(L"ole32.dll");
        const auto coInitialize = resolve<decltype(&CoInitializeEx)>(ole, "CoInitializeEx");
        coUninitialize = resolve<decltype(coUninitialize)>(ole, "CoUninitialize");
        const auto startup = resolve<decltype(&MFStartup)>(platform, "MFStartup");
        shutdown = resolve<decltype(shutdown)>(platform, "MFShutdown");
        attributes = resolve<decltype(attributes)>(platform, "MFCreateAttributes");
        mediaType = resolve<decltype(mediaType)>(platform, "MFCreateMediaType");
        buffer = resolve<decltype(buffer)>(platform, "MFCreateMemoryBuffer");
        sample = resolve<decltype(sample)>(platform, "MFCreateSample");
        writer = resolve<decltype(writer)>(readWrite, "MFCreateSinkWriterFromURL");
        checkHr(coInitialize(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
        comStarted = true;
        checkHr(startup(MF_VERSION, MFSTARTUP_FULL), "MFStartup");
        mfStarted = true;
    }

    ~MediaFoundation()
    {
        if (mfStarted) shutdown();
        if (comStarted) coUninitialize();
    }
};

void updateLuma(const QImage& source, int edge, uchar* target)
{
    const QImage gray = source.format() == QImage::Format_Grayscale8
                      ? source : source.convertToFormat(QImage::Format_Grayscale8);
    if (gray.isNull())
        throw VideoFailure{QStringLiteral("grayscale_conversion_failed")};
    if (gray.width() == edge && gray.height() == edge) {
        for (int y = 0; y < edge; ++y)
            std::memcpy(target + y * edge, gray.constScanLine(y), edge);
        return;
    }

    // Integer box bins partition the source pixels during reduction. A
    // sub-pixel bin during enlargement uses the pixel it starts in.
    std::array<int, RingVideoConfig::resolutions.back() + 1> xOffset;
    for (int x = 0; x <= edge; ++x)
        xOffset[x] = int(qint64(x) * gray.width() / edge);
    const uchar* pixels = gray.constBits();
    const auto stride = gray.bytesPerLine();
    for (int y = 0; y < edge; ++y) {
        const int top = int(qint64(y) * gray.height() / edge);
        const int bottom = std::max(top + 1, int(qint64(y + 1) * gray.height() / edge));
        for (int x = 0; x < edge; ++x) {
            const int left = xOffset[x];
            const int right = std::max(left + 1, xOffset[x + 1]);
            const auto area = qint64(right - left) * (bottom - top);
            qint64 sum = 0;
            for (int row = top; row < bottom; ++row) {
                const auto* line = pixels + row * stride;
                for (int col = left; col < right; ++col) sum += line[col];
            }
            *target++ = uchar((sum + area / 2) / area);
        }
    }
}

ComPtr<IMFMediaType> videoType(const MediaFoundation& mf, const RingVideoConfig& config,
                               const GUID& subtype)
{
    ComPtr<IMFMediaType> type;
    checkHr(mf.mediaType(type.GetAddressOf()), "MFCreateMediaType");
    checkHr(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "MF_MT_MAJOR_TYPE");
    checkHr(type->SetGUID(MF_MT_SUBTYPE, subtype), "MF_MT_SUBTYPE");
    checkHr(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "MF_MT_INTERLACE_MODE");
    const auto edge = UINT64(config.resolution);
    checkHr(type->SetUINT64(MF_MT_FRAME_SIZE, (edge << 32) | edge), "MF_MT_FRAME_SIZE");
    checkHr(type->SetUINT64(MF_MT_FRAME_RATE, (UINT64(config.fps) << 32) | 1), "MF_MT_FRAME_RATE");
    checkHr(type->SetUINT64(MF_MT_PIXEL_ASPECT_RATIO, (UINT64(1) << 32) | 1), "MF_MT_PIXEL_ASPECT_RATIO");
    return type;
}

constexpr int kFileNameAttempts = 1000;

QString trackPath(const QString& stem, int number, int track)
{
    const auto numberedStem = number == 1 ? stem : stem + QStringLiteral("_%1").arg(number);
    return numberedStem + (track == 0 ? QStringLiteral("_532nm.mp4") : QStringLiteral("_1064nm.mp4"));
}

struct Track {
    RingVideoRecorder::TrackResult result;
    QString tempPath;
    ComPtr<IMFSinkWriter> writer;
    DWORD stream = 0;
    QByteArray nv12;

    void discard()
    {
        writer.Reset();
        if (!tempPath.isEmpty() && QFile::remove(tempPath)) tempPath.clear();
    }

    ~Track() { discard(); }

    void fail(const QString& error)
    {
        result.error = error;
        discard();
    }

    void open(const MediaFoundation& mf, const RingVideoConfig& config, const QString& path)
    {
        result.path = path;
        QFile reservation(path + QStringLiteral(".tmp"));
        if (!reservation.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            throw VideoFailure{QStringLiteral("create_temp: %1").arg(reservation.errorString())};
        tempPath = reservation.fileName();
        reservation.close();

        ComPtr<IMFAttributes> attributes;
        checkHr(mf.attributes(attributes.GetAddressOf(), 1), "MFCreateAttributes");
        // Default Sink Writer selection is software-only. Keep its throttling
        // enabled so an encoder that falls behind cannot queue unbounded samples.
        checkHr(attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4),
                "MF_TRANSCODE_CONTAINERTYPE");
        const auto pathNative = QDir::toNativeSeparators(tempPath);
        checkHr(mf.writer(reinterpret_cast<LPCWSTR>(pathNative.utf16()), nullptr,
                          attributes.Get(), writer.GetAddressOf()), "MFCreateSinkWriterFromURL");
        const auto output = videoType(mf, config, MFVideoFormat_H264);
        checkHr(output->SetUINT32(MF_MT_AVG_BITRATE, config.bitrate()), "MF_MT_AVG_BITRATE");
        checkHr(writer->AddStream(output.Get(), &stream), "AddStream");
        const auto input = videoType(mf, config, MFVideoFormat_NV12);
        checkHr(input->SetUINT32(MF_MT_DEFAULT_STRIDE, config.resolution), "MF_MT_DEFAULT_STRIDE");
        checkHr(writer->SetInputMediaType(stream, input.Get(), nullptr), "SetInputMediaType");
        checkHr(writer->BeginWriting(), "BeginWriting");
        const int yBytes = config.resolution * config.resolution;
        nv12.resize(yBytes + yBytes / 2);
        std::memset(nv12.data() + yBytes, 128, yBytes / 2);
    }

    void write(const MediaFoundation& mf, qint64 pts, qint64 duration)
    {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> sample;
        const auto size = DWORD(nv12.size());
        BYTE* data = nullptr;
        checkHr(mf.buffer(size, buffer.GetAddressOf()), "MFCreateMemoryBuffer");
        checkHr(buffer->Lock(&data, nullptr, nullptr), "IMFMediaBuffer::Lock");
        std::memcpy(data, nv12.constData(), size);
        checkHr(buffer->Unlock(), "IMFMediaBuffer::Unlock");
        checkHr(buffer->SetCurrentLength(size), "SetCurrentLength");
        checkHr(mf.sample(sample.GetAddressOf()), "MFCreateSample");
        checkHr(sample->AddBuffer(buffer.Get()), "AddBuffer");
        checkHr(sample->SetSampleTime(pts), "SetSampleTime");
        checkHr(sample->SetSampleDuration(duration), "SetSampleDuration");
        checkHr(writer->WriteSample(stream, sample.Get()), "WriteSample");
        ++result.frames;
    }

    void finish(const QString& stem, int number, int index)
    {
        const auto hr = writer->Finalize();
        writer.Reset();
        if (hr != S_OK)
            throw VideoFailure{systemError(QStringLiteral("Finalize"), static_cast<DWORD>(hr))};
        const auto source = QDir::toNativeSeparators(tempPath);
        for (; number <= kFileNameAttempts; ++number) {
            const auto path = trackPath(stem, number, index);
            const auto destination = QDir::toNativeSeparators(path);
            if (MoveFileW(reinterpret_cast<LPCWSTR>(source.utf16()),
                          reinterpret_cast<LPCWSTR>(destination.utf16()))) {
                tempPath.clear();
                result.path = path;
                return;
            }
            const auto error = GetLastError();
            if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS)
                throw VideoFailure{systemError(QStringLiteral("MoveFileW"), error)};
        }
        throw VideoFailure{QStringLiteral("video_name_collision")};
    }
};

using Images = std::array<QImage, 2>;

struct RoundInfo {
    Round round;
    QString directory;
    QString suffix;
    RingVideoConfig config;
    Clock::time_point start;
};

struct RoundEnd {
    Clock::time_point when;
    QString reason;
};

struct Inbox {
    RoundInfo info;
    std::optional<Images> latest;
    std::optional<Images> terminal;
    std::optional<RoundEnd> end;
    qint64 inputFrames = 0;
    qint64 overwritten = 0;
    qint64 dropped = 0;
};

class Recording {
public:
    explicit Recording(const RoundInfo& info) : m_anchor(info.start), m_config(info.config) {}

    void open(const RoundInfo& info, const MediaFoundation& mf)
    {
        QDir directory(info.directory);
        if (!directory.mkpath(QStringLiteral(".")))
            throw VideoFailure{QStringLiteral("create_video_directory_failed")};
        auto suffix = info.suffix.trimmed();
        for (auto ch = suffix.begin(); ch != suffix.end(); ++ch) {
            if (*ch < QLatin1Char(' ') || QStringLiteral("\\/:*?\"<>|").contains(*ch))
                *ch = QLatin1Char('_');
        }
        if (!suffix.isEmpty()) suffix += QLatin1Char('_');
        m_stem = directory.absoluteFilePath(suffix
            + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"))
            + QStringLiteral("_session%1_round%2").arg(info.round.measurementSession).arg(info.round.roundGeneration));
        for (; m_fileNumber <= kFileNameAttempts; ++m_fileNumber) {
            const auto first = trackPath(m_stem, m_fileNumber, 0);
            const auto second = trackPath(m_stem, m_fileNumber, 1);
            if (!QFile::exists(first) && !QFile::exists(second) &&
                !QFile::exists(first + QStringLiteral(".tmp")) &&
                !QFile::exists(second + QStringLiteral(".tmp")))
                break;
        }
        if (m_fileNumber > kFileNameAttempts)
            throw VideoFailure{QStringLiteral("video_name_collision")};
        for (int index = 0; index < int(m_tracks.size()); ++index) {
            auto& track = m_tracks[index];
            try {
                track.open(mf, m_config, trackPath(m_stem, m_fileNumber, index));
            } catch (const VideoFailure& failure) {
                track.fail(failure.message);
            } catch (...) {
                track.fail(QStringLiteral("open_video_exception"));
            }
        }
    }

    void cache(const Images& images)
    {
        for (int index = 0; index < int(m_tracks.size()); ++index) {
            auto& track = m_tracks[index];
            if (!track.writer.Get()) continue;
            try {
                updateLuma(images[index], m_config.resolution, reinterpret_cast<uchar*>(track.nv12.data()));
            } catch (const VideoFailure& failure) {
                track.fail(failure.message);
            } catch (...) {
                track.fail(QStringLiteral("convert_video_frame_exception"));
            }
        }
        m_cached = true;
    }

    void writeNext(const MediaFoundation& mf)
    {
        const auto pts = m_frame * 10'000'000 / m_config.fps;
        const auto duration = (m_frame + 1) * 10'000'000 / m_config.fps - pts;
        for (auto& track : m_tracks) {
            if (!track.writer.Get()) continue;
            try {
                track.write(mf, pts, duration);
            } catch (const VideoFailure& failure) {
                track.fail(failure.message);
            } catch (...) {
                track.fail(QStringLiteral("write_video_frame_exception"));
            }
        }
        ++m_frame;
    }

    void writeDue(const MediaFoundation& mf, Clock::time_point until)
    {
        if (!m_cached || !hasWriter()) return;
        if (until - deadline() > 5s) {
            m_anchor = until - wallOffset(m_frame);
            ++m_wallResets;
        }
        for (int count = 0; count < m_config.fps && deadline() <= until && hasWriter(); ++count)
            writeNext(mf);
        if (deadline() <= until && hasWriter()) {
            ++m_catchUpLimits;
            m_retryAt = Clock::now() + wallOffset(1);
        } else {
            m_retryAt = {};
        }
    }

    Clock::time_point nextWake() const { return std::max(deadline(), m_retryAt); }
    bool hasWriter() const { return m_tracks[0].writer.Get() || m_tracks[1].writer.Get(); }

    void fail(const QString& error)
    {
        for (auto& track : m_tracks) {
            if (track.result.error.isEmpty()) track.fail(error);
        }
    }

    RingVideoRecorder::Result finish(const Inbox& inbox, const RoundEnd& end)
    {
        RingVideoRecorder::Result result;
        result.round = inbox.info.round;
        result.config = inbox.info.config;
        result.directory = inbox.info.directory;
        result.reason = end.reason;
        result.inputFrames = inbox.inputFrames;
        result.overwrittenInputFrames = inbox.overwritten;
        result.droppedInputFrames = inbox.dropped;
        result.wallDurationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            end.when - inbox.info.start).count();
        result.catchUpLimits = m_catchUpLimits;
        result.wallClockResets = m_wallResets;
        for (int index = 0; index < int(m_tracks.size()); ++index) {
            auto& track = m_tracks[index];
            if (track.writer.Get()) {
                try {
                    track.finish(m_stem, m_fileNumber, index);
                } catch (const VideoFailure& failure) {
                    track.fail(failure.message);
                } catch (...) {
                    track.fail(QStringLiteral("finalize_video_exception"));
                }
            }
            result.tracks[index] = track.result;
        }
        return result;
    }

private:
    std::chrono::nanoseconds wallOffset(qint64 index) const
    {
        return std::chrono::nanoseconds(index * 1'000'000'000 / m_config.fps);
    }
    Clock::time_point deadline() const { return m_anchor + wallOffset(m_frame); }

    Clock::time_point m_anchor, m_retryAt{};
    RingVideoConfig m_config;
    std::array<Track, 2> m_tracks;
    QString m_stem;
    int m_fileNumber = 1;
    qint64 m_frame = 0, m_catchUpLimits = 0, m_wallResets = 0;
    bool m_cached = false;
};
} // namespace

struct RingVideoRecorder::State {
    State(const Completion& callback, bool failLoad) : completion(callback), simulateMissingMf(failLoad) {}

    std::mutex mutex;
    std::condition_variable cv;
    // The oldest admitted round owns the encoder. One other round can wait
    // while it drains. Each owns at most one pending preview and one terminal.
    std::optional<Inbox> front, next;
    Round sealedThrough;
    bool stopping = false;
    bool disabled = false;
    bool retiring = false;
    std::atomic<bool> exited{false};

    std::mutex completionMutex;
    Completion completion;
    bool simulateMissingMf;

    // Owner thread only: remember a temporarily rejected round without
    // retaining either image or charging it to the previous encoder slot.
    std::optional<RoundInfo> overflow;
    qint64 overflowFrames = 0;

    void reportOverflow()
    {
        Result result;
        result.round = overflow->round;
        result.directory = overflow->directory;
        result.config = overflow->config;
        result.reason = QStringLiteral("video_round_queue_full");
        result.inputFrames = result.droppedInputFrames = std::exchange(overflowFrames, 0);
        for (auto& track : result.tracks) track.error = result.reason;
        overflow.reset();
        report(std::move(result));
    }

    void submit(RoundInfo info, Images images, bool terminal)
    {
        if (overflow && info.round < overflow->round) return;
        if (overflow && overflow->round < info.round)
            seal(overflow->round, QStringLiteral("next_round"));
        const auto when = info.start;
        std::optional<Images> replaced;
        {
            std::unique_lock<std::mutex> lock(mutex);
            if (stopping || disabled || retiring || info.round <= sealedThrough) return;
            auto* newest = next ? &*next : front ? &*front : nullptr;
            if (newest && info.round < newest->info.round) return;
            if (!newest || newest->info.round != info.round || newest->end) {
                if (newest && !newest->end) {
                    newest->end = RoundEnd{when, QStringLiteral("next_round")};
                    sealedThrough = std::max(sealedThrough, newest->info.round);
                }
                if (next) {
                    if (!overflow) overflow = info;
                    ++overflowFrames;
                    if (terminal) sealedThrough = info.round;
                    lock.unlock();
                    cv.notify_one();
                    if (terminal) reportOverflow();
                    return;
                }
                auto& slot = front ? next : front;
                slot.emplace();
                slot->info = std::move(info);
                if (overflow) {
                    // This round recovered a slot after a missing prefix.
                    slot->inputFrames = slot->dropped = std::exchange(overflowFrames, 0);
                    overflow.reset();
                }
                newest = &*slot;
            }
            ++newest->inputFrames;
            if (terminal) {
                newest->terminal = std::move(images);
                newest->end = RoundEnd{when, QStringLiteral("terminal_frame")};
                sealedThrough = std::max(sealedThrough, newest->info.round);
            } else {
                replaced = std::move(newest->latest);
                if (replaced) ++newest->overwritten;
                newest->latest = std::move(images);
            }
        }
        cv.notify_one();
    }

    void seal(Round round, const QString& reason, bool shutdown = false, bool disable = false)
    {
        const auto now = Clock::now();
        {
            const std::lock_guard<std::mutex> lock(mutex);
            if (round.valid()) sealedThrough = std::max(sealedThrough, round);
            for (auto* slot : {&front, &next}) {
                if (*slot && !(*slot)->end && (!round.valid() || (*slot)->info.round == round))
                    (*slot)->end = RoundEnd{now, reason};
            }
            stopping = stopping || shutdown;
            disabled = disabled || disable;
        }
        cv.notify_one();
        if (overflow && (!round.valid() || overflow->round <= round)) reportOverflow();
    }

    void enable()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        disabled = false;
    }

    Inbox popFront()
    {
        auto batch = std::move(*front);
        front = std::move(next);
        next.reset();
        return batch;
    }

    void report(Result result)
    {
        const std::lock_guard<std::mutex> lock(completionMutex);
        try {
            if (completion) completion(std::move(result));
        } catch (...) {
            // Receipt consumers have no ownership of the encoder or the capture path.
        }
    }

    void run()
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::optional<MediaFoundation> mf;
        std::optional<Recording> recording;
        for (;;) {
            Inbox batch;
            Clock::time_point cutoff;
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (recording) {
                    cv.wait_until(lock, recording->nextWake(), [this] { return front->end.has_value(); });
                } else {
                    cv.wait(lock, [this] { return front || stopping || disabled; });
                }
                if (!front) {
                    retiring = true;
                    return;
                }
                cutoff = Clock::now();
                if (front->end) {
                    batch = popFront();
                } else {
                    batch.info = front->info;
                    batch.latest = std::exchange(front->latest, std::nullopt);
                }
            }

            try {
                if (!recording) {
                    recording.emplace(batch.info);
                    if (!mf) {
                        mf.emplace();
                        try {
                            mf->start(simulateMissingMf);
                        } catch (...) {
                            mf.reset();
                            throw;
                        }
                    }
                    recording->open(batch.info, *mf);
                }
                if (batch.latest) recording->cache(*batch.latest);
                recording->writeDue(*mf, batch.end ? batch.end->when : cutoff);
                if (batch.terminal && recording->hasWriter()) {
                    recording->cache(*batch.terminal);
                    if (recording->hasWriter()) recording->writeNext(*mf);
                }
            } catch (const VideoFailure& failure) {
                if (!recording) throw;
                recording->fail(failure.message);
            } catch (...) {
                if (!recording) throw;
                recording->fail(QStringLiteral("record_video_exception"));
            }

            if (!batch.end && !recording->hasWriter()) {
                // Both channels failed. Report once per round and keep accepting
                // future rounds. The failed round cannot reopen on each preview.
                Inbox failed;
                {
                    const std::lock_guard<std::mutex> lock(mutex);
                    sealedThrough = std::max(sealedThrough, front->info.round);
                    failed = popFront();
                }
                failed.end = RoundEnd{Clock::now(), QStringLiteral("recording_failed")};
                batch = std::move(failed);
            }
            if (batch.end) {
                auto result = recording->finish(batch, *batch.end);
                recording.reset();
                report(std::move(result));
            }
        }
    }
};

#ifdef RING_VIDEO_RECORDER_TEST
bool RingVideoRecorder::verifyCapacityReceipts()
{
    // Deterministic: no worker can drain a slot until the test releases it.
    Result rejected;
    int reports = 0;
    State state([&](Result r) { ++reports; rejected = std::move(r); }, false);
    const auto add = [&](std::uint64_t n, bool final) {
        state.submit({{1,n}, {}, {}, {}, Clock::now()}, {}, final);
    };
    add(0, false); add(1, false); add(2, false); add(2, true); add(2, true);
    if (reports != 1 || rejected.round != Round{1,2} || rejected.saved() ||
        rejected.droppedInputFrames != 2 || state.next->dropped) return false;
    add(3, false);
    state.popFront();
    add(3, true);
    if (reports != 1 || state.next->info.round != Round{1,3} ||
        state.next->inputFrames != 2 || state.next->dropped != 1) return false;
    add(4, false);
    state.seal({1,4}, QStringLiteral("timeout_boundary"));
    return reports == 2 && rejected.round == Round{1,4} && rejected.droppedInputFrames == 1;
}
#endif

RingVideoRecorder::RingVideoRecorder(Completion completion) : m_completion(std::move(completion)) {}

RingVideoRecorder::~RingVideoRecorder()
{
    if (!m_state) return;
    requestShutdown();
    {
        const std::lock_guard<std::mutex> lock(m_state->completionMutex);
        m_state->completion = {};
    }
    // The worker owns its state and Media Foundation handles even if a blocked
    // system call outlives the GUI's shutdown grace.
    if (m_worker.joinable()) m_worker.detach();
}

void RingVideoRecorder::setConfig(const RingVideoConfig& config)
{
    if (m_state && m_config.enabled != config.enabled) {
        if (config.enabled) m_state->enable();
        else m_state->seal({}, QStringLiteral("recording_disabled"), false, true);
    }
    m_config = config.normalized();
}

void RingVideoRecorder::submitFrame(Round round, const QString& directory, const QString& suffix,
                                   const QImage& img532, const QImage& img1064, bool roundComplete)
{
    if (!m_config.enabled || directory.isEmpty() || img532.isNull() || img1064.isNull() ||
        !round.valid() || m_shutdownRequested || m_threadStartFailure == round) return;
    RoundInfo info{round, directory, suffix, m_config, Clock::now()};
    if (m_state && stopped()) {
        m_worker.detach();
        m_state.reset();
    }
    if (!m_state) {
        try {
            bool simulateMissingMf = false;
#ifdef RING_VIDEO_RECORDER_TEST
            simulateMissingMf = m_simulateMissingMf;
#endif
            auto state = std::make_shared<State>(m_completion, simulateMissingMf);
            m_worker = std::thread([state] {
                try {
                    state->run();
                } catch (...) {
                    // Keep the application alive even if the worker cannot
                    // continue after an unexpected runtime failure.
                }
                {
                    const std::lock_guard<std::mutex> lock(state->mutex);
                    state->exited.store(true, std::memory_order_release);
                }
                state->cv.notify_all();
            });
            m_state = std::move(state);
        } catch (...) {
            m_threadStartFailure = round;
            Result result;
            result.round = round;
            result.config = m_config;
            result.directory = directory;
            result.reason = QStringLiteral("worker_start_failed");
            result.inputFrames = 1;
            for (auto& track : result.tracks) track.error = result.reason;
            if (m_completion) m_completion(std::move(result));
            return;
        }
    }
    if (!stopped()) m_state->submit(std::move(info), {img532, img1064}, roundComplete);
}

void RingVideoRecorder::finalizeRound(Round round)
{
    if (m_state && round.valid()) m_state->seal(round, QStringLiteral("timeout_boundary"));
}

void RingVideoRecorder::finalizeActive(const QString& reason)
{
    if (m_state) m_state->seal({}, reason);
}

void RingVideoRecorder::requestShutdown()
{
    if (m_shutdownRequested) return;
    m_shutdownRequested = true;
    if (m_state) m_state->seal({}, QStringLiteral("window_closed"), true);
}

bool RingVideoRecorder::stopped() const
{
    return !m_state || m_state->exited.load(std::memory_order_acquire);
}

bool RingVideoRecorder::shutdown(int timeoutMs)
{
    requestShutdown();
    if (!m_state) return true;
    std::unique_lock<std::mutex> lock(m_state->mutex);
    return m_state->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return stopped(); });
}
