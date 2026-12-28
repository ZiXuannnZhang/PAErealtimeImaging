#include "RingVideoRecorder.h"
#include "RingVideoDeadline.h"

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
qint64 steadyNs(Clock::time_point at) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}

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
#ifdef RING_VIDEO_RECORDER_TEST
    int failPhase=0, stallMs=0;
#endif

    void discard()
    {
        writer.Reset();
        // Preserve a sealed unpublished MP4 separately from an unfinished
        // container. A retained name is not a guarantee of decodability.
        if (!tempPath.isEmpty() && (result.finalized || result.frames)) {
            result.retainedTemp=tempPath;
            tempPath.clear();
        } else if (!tempPath.isEmpty() && QFile::remove(tempPath)) tempPath.clear();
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
#ifdef RING_VIDEO_RECORDER_TEST
        if (stallMs) { std::this_thread::sleep_for(std::chrono::milliseconds(stallMs)); stallMs=0; }
        if (failPhase==1) throw VideoFailure{QStringLiteral("injected_WriteSample")};
#endif
        checkHr(writer->WriteSample(stream, sample.Get()), "WriteSample");
        if (!result.frames) {
            result.firstWriteNs = steadyNs(Clock::now());
            result.firstPts100ns = pts;
        }
        result.lastPts100ns = pts;
        result.duration100ns=pts+duration;
        ++result.frames;
    }

    void finish(const QString& stem, int number, int index)
    {
#ifdef RING_VIDEO_RECORDER_TEST
        if (failPhase==2) throw VideoFailure{QStringLiteral("injected_Finalize")};
#endif
        const auto hr = writer->Finalize();
        writer.Reset();
        if (hr != S_OK)
            throw VideoFailure{systemError(QStringLiteral("Finalize"), static_cast<DWORD>(hr))};
        result.finalized=true;
#ifdef RING_VIDEO_RECORDER_TEST
        if (failPhase==3) throw VideoFailure{QStringLiteral("injected_MoveFileW")};
#endif
        const auto source = QDir::toNativeSeparators(tempPath);
        for (; number <= kFileNameAttempts; ++number) {
            const auto path = trackPath(stem, number, index);
            const auto destination = QDir::toNativeSeparators(path);
            if (MoveFileW(reinterpret_cast<LPCWSTR>(source.utf16()),
                          reinterpret_cast<LPCWSTR>(destination.utf16()))) {
                tempPath.clear();
                result.path = path;
                result.published=true;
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
    quint64 instance=0;
    bool partial=false;
#ifdef RING_VIDEO_RECORDER_TEST
    int failPhase=0, failTrack=0, stallMs=0;
#endif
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
    RingVideoDeadline life;
    QString closingReason;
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
#ifdef RING_VIDEO_RECORDER_TEST
                if (index==info.failTrack) { track.failPhase=info.failPhase; track.stallMs=info.stallMs; }
#endif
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
        result.instance=inbox.info.instance;
        result.terminal=bool(inbox.terminal);
        result.firstInputNs=steadyNs(inbox.info.start);
        result.lastInputNs=steadyNs(inbox.life.last);
        result.cutoffNs=steadyNs((std::min)(inbox.life.boundary,end.when));
        result.cutoffReason=inbox.closingReason.isEmpty()?end.reason:inbox.closingReason;
        result.partialStart=inbox.info.partial;
        result.inputFrames = inbox.inputFrames;
        result.overwrittenInputFrames = inbox.overwritten;
        result.droppedInputFrames = inbox.dropped;
        result.wallDurationMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::max(end.when,inbox.info.start) - inbox.info.start).count();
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
        const auto expected=result.wallDurationMs*10000;
        const auto tolerance=10000000/m_config.fps;
        result.timelineComplete=!m_wallResets && !m_catchUpLimits &&
            result.tracks[0].duration100ns==result.tracks[1].duration100ns &&
            result.tracks[0].duration100ns+tolerance>=expected;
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
    explicit State(Completion callback) : completion(std::move(callback)) {}
    std::mutex mutex,completionMutex;
    std::condition_variable cv;
    Completion completion;
    std::optional<Inbox> front,next;
    Round sealedThrough, lastBoundary, missed, stoppedInputThrough;
    Clock::time_point boundaryAt{};
    QString boundaryReason;
    quint64 session=0, serial=0, stoppedSessionThrough=0;
    bool stopping=false, disabled=false, simulateMissingMf=false, draining=false;
    std::atomic<bool> exited{false}, timedOut{false};
#ifdef RING_VIDEO_RECORDER_TEST
    int failPhase=0, failTrack=0, stallMs=0;
#endif

    void report(Result result)
    {
        const std::lock_guard<std::mutex> lock(completionMutex);
        result.unconfirmed |= timedOut.load();
        try { if (completion) completion(std::move(result)); } catch (...) {}
    }

    Inbox* lookup(Round round) {
        if (front && front->info.round==round) return &*front;
        if (next && next->info.round==round) return &*next;
        return nullptr;
    }

    void close(Inbox& box,Clock::time_point now,const QString& reason)
    {
        if (box.end) return;
        box.end=RoundEnd{std::max(box.info.start,box.life.cutoff(now)),reason};
        sealedThrough=std::max(sealedThrough,box.info.round);
    }

    void expire(Inbox& box,Clock::time_point now)
    {
        if (now<box.life.expires() || box.end) return;
        close(box,now,!box.closingReason.isEmpty() ? box.closingReason :
              now>=box.life.start+RingVideoDeadline::limit ?
              QStringLiteral("duration_limit") : QStringLiteral("idle_limit"));
    }

    // Invoked at the source, not by a queued Qt delivery. Count/gate may
    // precede the corresponding terminal by a controller/render backlog.
    void boundary(Round round,const QString& reason,Clock::time_point now)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!round.valid() || stopping || (session && session!=round.measurementSession)) return;
        if (lastBoundary<round) {
            lastBoundary=round; boundaryAt=now; boundaryReason=reason;
        }
        if (auto* box=lookup(round); box && !box->end && box->closingReason.isEmpty()) {
            box->life.close(now);
            box->closingReason=reason;
        }
        cv.notify_one();
    }

    void closeInput(Inbox& box, Clock::time_point now, const QString& reason) {
        if (!box.end && box.closingReason.isEmpty()) {
            box.life.close(now);
            box.closingReason = reason;
        }
    }

    void fenceSession(quint64 ended, Clock::time_point now, const QString& reason) {
        if (!ended) return;
        stoppedSessionThrough = std::max(stoppedSessionThrough, ended);
        for (auto* slot : {&front, &next})
            if (*slot && (*slot)->info.round.measurementSession <= ended)
                closeInput(**slot, now, reason);
    }

    void miss(Round round,bool terminal) {
        std::lock_guard<std::mutex> lock(mutex);
        auto* box = lookup(round);
        if (!box && session && session!=round.measurementSession) return;
        if (box && !box->end) {
            ++box->dropped;
            if (terminal) close(*box,Clock::now(),QStringLiteral("terminal_unavailable"));
        } else if (terminal) sealedThrough=std::max(sealedThrough,round);
        else missed=round;
        cv.notify_one();
    }

    static Result rejected(const RoundInfo& info, const QString& why) {
        Result result;
        result.round=info.round; result.config=info.config; result.directory=info.directory;
        result.instance=info.instance; result.reason=why;
        result.inputFrames=result.droppedInputFrames=1;
        for(auto& t:result.tracks) t.error=why;
        return result;
    }

    bool submit(RoundInfo info,Images images,bool terminal,quint64 existingOnly=0)
    {
        std::optional<Images> replaced;
        std::unique_lock<std::mutex> lock(mutex);
        const auto when=info.start;
        if (stopping || disabled || exited) return false;
        auto* box=lookup(info.round);
        if (existingOnly) {
            if (!terminal || !box || box->info.instance != existingOnly) return false;
        } else if ((session && session != info.round.measurementSession) ||
                   info.round.measurementSession <= stoppedSessionThrough ||
                   (stoppedInputThrough.valid() && info.round <= stoppedInputThrough)) {
            return false;
        }
        if (box) {
            expire(*box,when);
            if (box->end) return false;
        } else {
            auto* newest=next ? &*next : front ? &*front : nullptr;
            if (info.round<=sealedThrough || info.round<lastBoundary ||
                (newest && info.round<newest->info.round)) return false;
            info.instance=++serial;
            if (info.round==lastBoundary && when>=boundaryAt+RingVideoDeadline::grace) {
                sealedThrough=std::max(sealedThrough,info.round);
                lock.unlock();
                report(rejected(info,QStringLiteral("input_after_deadline")));
                return false;
            }
            if (newest && !newest->end && newest->closingReason.isEmpty())
                close(*newest,when,QStringLiteral("next_round"));
            if (next) {
                // The two slots include an encoder currently in Finalize.
                // Reject this whole third round once, never silently restart
                // halfway through it or charge its loss to the previous slot.
                sealedThrough=std::max(sealedThrough,info.round);
                lock.unlock();
                cv.notify_one();
                report(rejected(info,QStringLiteral("video_round_queue_full")));
                return false;
            }
            auto& slot=front ? next : front;
            slot.emplace();
            box=&*slot;
            box->info=std::move(info);
            box->life.start=box->life.last=when;
            if (box->info.round==missed) ++box->dropped;
            if (box->info.round==lastBoundary) {
                box->life.close(boundaryAt);
                box->closingReason=boundaryReason;
            }
        }
        if (!box->life.accept(when)) { expire(*box,when); cv.notify_one(); return false; }
        ++box->inputFrames;
        if (terminal) {
            box->terminal=std::move(images);
            close(*box,when,QStringLiteral("terminal_frame"));
        } else {
            replaced=std::move(box->latest);
            if (replaced) ++box->overwritten; // expected latest-wins previews
            box->latest=std::move(images);
        }
        lock.unlock();
        cv.notify_one();
        return true;
    }

    void seal(const QString& reason,bool shutdown=false,bool disable=false) {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto* slot:{&front,&next})
            if (*slot) close(**slot,Clock::now(),reason);
        stopping|=shutdown; disabled|=disable;
        cv.notify_one();
    }

    void releaseFront() {
        front=std::move(next); next.reset(); draining=false;
    }

    void retireFailedRecording() {
        // run() unwound on the encoder thread: all its MF/COM resources
        // have been released. Retire only the affected inbox. Keep the
        // next one, the source identity, the shutdown flag and tombstones.
        std::optional<Inbox> failed;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!front) return;
            sealedThrough=std::max(sealedThrough,front->info.round);
            failed=std::move(front);
            releaseFront();
        }
        auto result=rejected(failed->info,QStringLiteral("worker_exception_unconfirmed"));
        result.inputFrames=failed->inputFrames;
        result.overwrittenInputFrames=failed->overwritten;
        result.droppedInputFrames+=failed->dropped;
        result.partialStart=failed->info.partial;
        result.unconfirmed=true;
        report(std::move(result));
    }

    void run()
    {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        std::optional<MediaFoundation> mf;
        std::optional<Recording> recording;
        for (;;) {
            Inbox batch;
            Clock::time_point cutoff;
            {
                std::unique_lock<std::mutex> lock(mutex);
                for (;;) {
                    if (!front) {
                        if (stopping) return;
                        cv.wait(lock);
                        continue;
                    }
                    const auto now=Clock::now();
                    expire(*front,now);
                    if (next) expire(*next,now);
                    const auto due=front->life.expires();
                    auto wake=due;
                    if (recording && front->life.boundary==RingVideoDeadline::Time::max())
                        wake=std::min(wake,recording->nextWake());
                    if (!recording || front->end || wake<=now) break;
                    cv.wait_until(lock,wake);
                }
                cutoff=std::max(front->info.start,front->life.cutoff(Clock::now()));
                batch.info=front->info;
                batch.latest=std::exchange(front->latest,std::nullopt);
                if (front->end) {
                    batch.life=front->life;
                    batch.closingReason=front->closingReason;
                    batch.terminal=std::exchange(front->terminal,std::nullopt);
                    batch.end=front->end;
                    batch.inputFrames=front->inputFrames;
                    batch.dropped=front->dropped;
                    batch.overwritten=front->overwritten;
                    draining=true;
                }
            }
#ifdef RING_VIDEO_RECORDER_TEST
            if(batch.info.failPhase==4) throw VideoFailure{QStringLiteral("worker_exception")};
#endif
            try {
                if (!recording) {
                    recording.emplace(batch.info);
                    if (!mf) {
                        mf.emplace();
                        try { mf->start(simulateMissingMf); }
                        catch (...) { mf.reset(); throw; }
                    }
                    recording->open(batch.info,*mf);
                }
                if (batch.latest) recording->cache(*batch.latest);
                recording->writeDue(*mf,batch.end ? batch.end->when : cutoff);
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
                std::lock_guard<std::mutex> lock(mutex);
                close(*front,Clock::now(),QStringLiteral("recording_failed"));
                batch=*front;
                draining=true;
            }
            if (batch.end) {
                auto result=recording->finish(batch,*batch.end);
                recording.reset();
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    releaseFront();
                }
                report(std::move(result));
            }
        }
    }
};

#ifdef RING_VIDEO_RECORDER_TEST
bool RingVideoRecorder::verifyCapacityReceipts()
{
    Result rejected;
    int reports=0;
    State state([&](Result r) { ++reports; rejected=std::move(r); });
    const auto add=[&](std::uint64_t n,bool final) {
        return state.submit({{1,n},{},{},{},Clock::now()},{},final);
    };
    add(0,false);
    state.boundary({1,0},QStringLiteral("count"),Clock::now());
    add(1,false); add(2,false); add(2,true); add(2,true);
    if (reports!=1 || rejected.round!=Round{1,2} || rejected.saved() ||
        rejected.droppedInputFrames!=1 || state.next->dropped) return false;
    if (!add(0,true) || !state.front->terminal || add(0,true)) return false;
    state.releaseFront();
    state.seal(QStringLiteral("recording_disabled"),false,true);
    state.disabled=false;
    return !add(1,false) && !add(2,true) && add(3,true);
}
void RingVideoRecorder::injectFailure(int phase,int track,int stallMs) {
    m_state->failPhase=phase; m_state->failTrack=track; m_state->stallMs=stallMs;
}
#endif

RingVideoRecorder::RingVideoRecorder(Completion completion)
    :m_completion(std::move(completion)),m_state(std::make_shared<State>(m_completion)) {}

RingVideoRecorder::~RingVideoRecorder()
{
    requestShutdown();
    {
        std::lock_guard<std::mutex> lock(m_state->completionMutex);
        m_state->completion={};
    }
    if (m_worker.joinable()) {
        if (stopped()) m_worker.join();
        else m_worker.detach(); // self-owned state, no callbacks to the destroyed GUI
    }
}

void RingVideoRecorder::setConfig(const RingVideoConfig& config) {
    if (!config.enabled) m_state->seal(QStringLiteral("recording_disabled"),false,true);
    else {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->disabled=false;
    }
    m_config=config.normalized();
}

RingVideoRecorder::BoundarySink RingVideoRecorder::boundarySink() const {
    return [weak=std::weak_ptr<State>(m_state)](Round round,const QString& reason,Time now) {
        if(auto s=weak.lock()) s->boundary(round,reason,now);
    };
}

void RingVideoRecorder::beginMeasurement(quint64 session) {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->session && m_state->session < session)
        m_state->fenceSession(m_state->session, Clock::now(), QStringLiteral("session_changed"));
    m_state->session=session;
    m_state->cv.notify_one();
}

void RingVideoRecorder::endMeasurement(quint64 session) {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->fenceSession(session, Clock::now(), QStringLiteral("measurement_stopped"));
    m_state->cv.notify_one();
}

void RingVideoRecorder::suspendImaging(paimage::RoundIdentity through) {
    if (!through.valid()) return;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->stoppedInputThrough = std::max(m_state->stoppedInputThrough, through);
    const auto now = Clock::now();
    for (auto* slot : {&m_state->front, &m_state->next})
        if (*slot && (*slot)->info.round <= through)
            m_state->closeInput(**slot, now, QStringLiteral("imaging_stopped"));
    m_state->cv.notify_one();
}

void RingVideoRecorder::missFrame(Round round,bool terminal) {
    m_state->miss(round,terminal);
}

bool RingVideoRecorder::awaitingTerminalForSession(quint64 session) const {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (!session || m_state->stopping || m_state->disabled) return false;
    const auto now=Clock::now();
    for (const auto* slot : {&m_state->front,&m_state->next})
        if (*slot && (*slot)->info.round.measurementSession==session && !(*slot)->end &&
            now<(*slot)->life.expires()) return true;
    return false;
}

quint64 RingVideoRecorder::openInstance(Round round) const {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->stopping || m_state->disabled) return 0;
    const auto* box=m_state->lookup(round);
    return box && !box->end && Clock::now()<box->life.expires() ? box->info.instance : 0;
}

bool RingVideoRecorder::deliverTerminal(Round round,quint64 instance,const QImage& a,const QImage& b) {
    if (!instance || a.isNull() || b.isNull() || !m_config.enabled || m_shutdownRequested) return false;
    return m_state->submit({round,{},{},m_config,Clock::now()},{a,b},true,instance);
}

QString RingVideoRecorder::status() const {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (!m_config.enabled) return QStringLiteral("录像未开启");
    const auto* box=m_state->next ? &*m_state->next : m_state->front ? &*m_state->front : nullptr;
    if (!box) return QStringLiteral("录像：等待保存、成像和有效输入");
    if (box->end || !box->closingReason.isEmpty()) return QStringLiteral("录像：封口中");
    return box->info.partial ? QStringLiteral("录像中（部分轮）") : QStringLiteral("录像中");
}

bool RingVideoRecorder::submitFrame(Round round,const QString& directory,const QString& suffix,
                                    const QImage& img532,const QImage& img1064,bool roundComplete,
                                    bool partialStart)
{
    if (!m_config.enabled || !round.valid() || m_shutdownRequested || m_threadStartFailure==round)
        return false;
    if (directory.isEmpty() || img532.isNull() || img1064.isNull()) {
        missFrame(round,roundComplete);
        return false;
    }
    RoundInfo info{round,directory,suffix,m_config,Clock::now()};
    info.partial=partialStart;
#ifdef RING_VIDEO_RECORDER_TEST
    info.failPhase=m_state->failPhase; info.failTrack=m_state->failTrack; info.stallMs=m_state->stallMs;
#endif
    if (!m_worker.joinable()) {
        try {
#ifdef RING_VIDEO_RECORDER_TEST
            m_state->simulateMissingMf=m_simulateMissingMf;
#endif
            m_worker=std::thread([state=m_state] {
                for (;;) {
                    try { state->run(); break; }
                    catch (...) { state->retireFailedRecording(); }
                }
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->exited.store(true,std::memory_order_release);
                }
                state->cv.notify_all();
            });
        } catch (...) {
            m_threadStartFailure=round;
            if (m_completion) m_completion(State::rejected(info,QStringLiteral("worker_start_failed")));
            return false;
        }
    }
    return m_state->submit(std::move(info),{img532,img1064},roundComplete);
}
void RingVideoRecorder::finalizeRound(Round round) {
    boundarySink()(round,QStringLiteral("timeout_boundary"),Clock::now());
}
void RingVideoRecorder::finalizeActive(const QString& reason) { m_state->seal(reason); }
void RingVideoRecorder::requestShutdown() {
    if (m_shutdownRequested) return;
    m_shutdownRequested=true;
    m_state->seal(QStringLiteral("window_closed"),true);
}
void RingVideoRecorder::markShutdownTimeout() { m_state->timedOut=true; }
bool RingVideoRecorder::stopped() const {
    return !m_worker.joinable() || m_state->exited.load(std::memory_order_acquire);
}
bool RingVideoRecorder::shutdown(int timeoutMs) {
    requestShutdown();
    std::unique_lock<std::mutex> lock(m_state->mutex);
    const bool done=m_state->cv.wait_for(lock,std::chrono::milliseconds(timeoutMs),[this]{return stopped();});
    if (!done) markShutdownTimeout();
    return done;
}
