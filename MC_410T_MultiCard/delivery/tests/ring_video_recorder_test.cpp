#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"
#include "RingVideoRecorder.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Result = RingVideoRecorder::Result;
using Round = paimage::RoundIdentity;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void checkHr(HRESULT hr, const char* operation)
{
    if (FAILED(hr))
        throw std::runtime_error(QStringLiteral("%1 (0x%2)").arg(QString::fromLatin1(operation))
            .arg(DWORD(hr), 8, 16, QLatin1Char('0')).toStdString());
}

bool mfLoaded()
{
    return GetModuleHandleW(L"mfplat.dll") || GetModuleHandleW(L"mfreadwrite.dll");
}

class Receipts {
public:
    RingVideoRecorder::Completion callback()
    {
        return [this](Result result) {
            {
                const std::lock_guard<std::mutex> lock(m_mutex);
                m_results.push_back(std::move(result));
            }
            m_cv.notify_all();
        };
    }

    std::size_t count() {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_results.size();
    }

    Result wait(std::size_t index = 0)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        require(m_cv.wait_for(lock, 12s, [&] { return m_results.size() > index; }), "missing recording receipt");
        return m_results[index];
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::vector<Result> m_results;
};

struct Decoded {
    int frames = 0;
    int firstLuma = 0;
    int lastLuma = 0;
};

class Decoder {
public:
    Decoder()
    {
        try {
            m_platform = LoadLibraryW(L"mfplat.dll");
            m_readWrite = LoadLibraryW(L"mfreadwrite.dll");
            require(m_platform && m_readWrite, "source reader DLLs unavailable");
            const auto startup = resolve<decltype(&MFStartup)>(m_platform, "MFStartup");
            m_shutdown = resolve<decltype(&MFShutdown)>(m_platform, "MFShutdown");
            m_type = resolve<decltype(&MFCreateMediaType)>(m_platform, "MFCreateMediaType");
            m_attributes = resolve<decltype(&MFCreateAttributes)>(m_platform, "MFCreateAttributes");
            m_reader = resolve<decltype(&MFCreateSourceReaderFromURL)>(m_readWrite, "MFCreateSourceReaderFromURL");
            checkHr(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "decoder COM");
            m_com = true;
            checkHr(startup(MF_VERSION, MFSTARTUP_FULL), "decoder MFStartup");
            m_started = true;
        } catch (...) {
            close();
            throw;
        }
    }

    ~Decoder() { close(); }

    Decoded decode(const RingVideoRecorder::TrackResult& track, const RingVideoConfig& config)
    {
        if (!track.error.isEmpty()) throw std::runtime_error(track.error.toStdString());
        require(QFileInfo(track.path).size() > 0, "MP4 absent or empty");
        ComPtr<IMFAttributes> options;
        checkHr(m_attributes(options.GetAddressOf(), 1), "source reader attributes");
        checkHr(options->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, TRUE), "MF_SOURCE_READER_DISABLE_DXVA");
        ComPtr<IMFSourceReader> reader;
        const auto path = QDir::toNativeSeparators(track.path);
        checkHr(m_reader(reinterpret_cast<LPCWSTR>(path.utf16()), options.Get(), reader.GetAddressOf()),
                "MFCreateSourceReaderFromURL");
        constexpr DWORD stream = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        ComPtr<IMFMediaType> native;
        checkHr(reader->GetNativeMediaType(stream, 0, native.GetAddressOf()), "native media type");
        GUID codec{};
        checkHr(native->GetGUID(MF_MT_SUBTYPE, &codec), "native codec");
        require(codec == MFVideoFormat_H264, "file video track is not H.264");

        ComPtr<IMFMediaType> output;
        checkHr(m_type(output.GetAddressOf()), "decoder media type");
        checkHr(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "decoder major type");
        checkHr(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "decoder NV12");
        checkHr(reader->SetCurrentMediaType(stream, nullptr, output.Get()), "select decoded NV12");
        ComPtr<IMFMediaType> current;
        checkHr(reader->GetCurrentMediaType(stream, current.GetAddressOf()), "decoded media type");
        UINT64 size = 0;
        checkHr(current->GetUINT64(MF_MT_FRAME_SIZE, &size), "decoded frame size");
        require((size >> 32) == UINT64(config.resolution) && UINT32(size) == UINT32(config.resolution),
                "decoded video dimensions differ");

        Decoded outputFrames;
        for (;;) {
            DWORD flags = 0;
            LONGLONG pts = 0;
            ComPtr<IMFSample> sample;
            checkHr(reader->ReadSample(stream, 0, nullptr, &flags, &pts, sample.GetAddressOf()), "ReadSample");
            if (sample.Get()) {
                const auto expectedPts = qint64(outputFrames.frames) * 10'000'000 / config.fps;
                require(std::abs(pts - expectedPts) < 20'000, "decoded PTS does not follow configured CFR");
                ComPtr<IMFMediaBuffer> buffer;
                checkHr(sample->ConvertToContiguousBuffer(buffer.GetAddressOf()), "decoded frame buffer");
                BYTE* pixels = nullptr;
                DWORD bytes = 0;
                checkHr(buffer->Lock(&pixels, nullptr, &bytes), "lock decoded frame");
                const int luma = bytes >= DWORD(config.resolution) ? pixels[config.resolution / 2] : -1;
                checkHr(buffer->Unlock(), "unlock decoded frame");
                require(luma >= 0, "decoded frame has no luma");
                if (++outputFrames.frames == 1) outputFrames.firstLuma = luma;
                outputFrames.lastLuma = luma;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
            require(!(flags & MF_SOURCE_READERF_ERROR), "source reader signaled a decode error");
        }
        require(outputFrames.frames > 0 && outputFrames.frames == track.frames,
                "decoded frame count differs from writer receipt");
        return outputFrames;
    }

private:
    template<typename Function>
    static Function resolve(HMODULE library, const char* name)
    {
        const auto address = GetProcAddress(library, name);
        require(address, name);
        return reinterpret_cast<Function>(address);
    }

    void close()
    {
        if (m_started) m_shutdown();
        if (m_com) CoUninitialize();
        if (m_readWrite) FreeLibrary(m_readWrite);
        if (m_platform) FreeLibrary(m_platform);
    }

    HMODULE m_platform = nullptr, m_readWrite = nullptr;
    decltype(&MFShutdown) m_shutdown = nullptr;
    decltype(&MFCreateMediaType) m_type = nullptr;
    decltype(&MFCreateAttributes) m_attributes = nullptr;
    decltype(&MFCreateSourceReaderFromURL) m_reader = nullptr;
    bool m_com = false, m_started = false;
};

QImage gradient(int width, int height, int level)
{
    QImage image(width, height, QImage::Format_Grayscale8);
    for (int y = 0; y < height; ++y) {
        auto* row = image.scanLine(y);
        for (int x = 0; x < width; ++x)
            row[x] = uchar(level + (x + y) * 36 / (width + height - 2));
    }
    return image;
}

std::array<Decoded, 2> checkPair(Decoder& decoder, const Result& result)
{
    if (!result.publishedPair())
        throw std::runtime_error(QStringLiteral("video failed: [%1] [%2]").arg(
            result.tracks[0].error, result.tracks[1].error).toStdString());
    QDir directory(result.directory);
    require(directory.entryList({"*.tmp"}, QDir::Files).isEmpty(), "leftover temporary output");
    require(directory.entryList({"*.mp4"}, QDir::Files).size() == 2, "expected one pair in round directory");
    require(result.tracks[0].path.endsWith("_532nm.mp4") &&
            result.tracks[1].path.endsWith("_1064nm.mp4"), "wavelength filenames are wrong");
    return {decoder.decode(result.tracks[0], result.config), decoder.decode(result.tracks[1], result.config)};
}

void verifyConfigAndIsolation(const QTemporaryDir& work)
{
    const RingVideoConfig defaults;
    require(!defaults.enabled && defaults.resolution == 1280 && defaults.fps == 30, "factory defaults");
    require(RingVideoConfig{true, 641, 25}.normalized() == RingVideoConfig{true, 1280, 30}, "invalid defaults");
    constexpr int rates[5][3] = {{1'080'000, 1'200'000, 1'620'000}, {1'980'000, 2'200'000, 2'970'000},
        {2'970'000, 3'300'000, 4'455'000}, {4'500'000, 5'000'000, 6'750'000}, {6'300'000, 7'000'000, 9'450'000}};
    for (std::size_t edge = 0; edge < RingVideoConfig::resolutions.size(); ++edge) {
        for (std::size_t fps = 0; fps < RingVideoConfig::frameRates.size(); ++fps) {
            const RingVideoConfig config{true, RingVideoConfig::resolutions[edge], RingVideoConfig::frameRates[fps]};
            require(config == config.normalized() && config.bitrate() == rates[edge][fps], "preset bitrate");
        }
    }

    require(!mfLoaded(), "MF was already loaded before the disabled test");
    RingVideoRecorder recorder({});
    const auto image = gradient(40, 40, 20);
    const auto directory = work.filePath("disabled/recon_png");
    recorder.submitFrame({1, 0}, directory, {}, image, image, true);
    require(!recorder.workerStarted() && !mfLoaded(), "disabled input started the backend");
    recorder.setConfig({true, 640, 24});
    recorder.finalizeRound({1, 1});
    recorder.submitFrame({1, 2}, {}, {}, image, image, false);
    recorder.submitFrame({1, 2}, directory, {}, image, {}, false);
    require(recorder.shutdown(0) && !recorder.workerStarted() && !mfLoaded() && !QFile::exists(directory),
            "zero-frame/unsaved round created a worker, DLL or disk output");
    std::cout << "PASS defaults, 15 bitrates, disabled zero worker/MF/files, empty and unsaved rounds\n";
}

void verifyFailures(const QTemporaryDir& work)
{
    const auto image = gradient(40, 40, 20);
    const auto noMfDir = work.filePath("missing-mf/recon_png");
    {
        Receipts receipts;
        RingVideoRecorder recorder(receipts.callback());
        recorder.simulateMissingMediaFoundation();
        recorder.setConfig({true, 640, 24});
        recorder.submitFrame({2, 0}, noMfDir, {}, image, image, false);
        const auto result = receipts.wait();
        require(!result.saved() && result.tracks[0].error.contains("LoadLibraryW") &&
                !QFile::exists(noMfDir) && !mfLoaded(), "missing MF did not fail softly");
        require(recorder.shutdown(3000), "missing-MF shutdown");
    }
    {
        QFile occupied(work.filePath("not-a-directory"));
        require(occupied.open(QIODevice::WriteOnly), "failed to create invalid target fixture");
        occupied.close();
        Receipts receipts;
        RingVideoRecorder recorder(receipts.callback());
        recorder.setConfig({true, 640, 24});
        recorder.submitFrame({2, 1}, occupied.fileName() + "/recon_png", {}, image, image, true);
        const auto failed = receipts.wait();
        require(!failed.saved() && failed.tracks[1].error == "create_video_directory_failed", "invalid directory receipt");
        require(recorder.shutdown(3000), "failed-directory shutdown");
        require(QDir(work.path()).entryList({"*.tmp", "*.mp4"}, QDir::Files).isEmpty(), "failed path left output");
    }
    std::cout << "PASS simulated MF LoadLibraryW failure and invalid output directory fail-soft\n";
}

void verifyModes(Decoder& decoder, const QTemporaryDir& work)
{
    Receipts receipts;
    RingVideoRecorder recorder(receipts.callback());
    const auto image532 = gradient(672, 672, 24);
    const auto image1064 = gradient(640, 640, 160).convertToFormat(QImage::Format_RGB32);
    quint64 round = 0;
    for (int edge : RingVideoConfig::resolutions) {
        for (int fps : RingVideoConfig::frameRates) {
            const RingVideoConfig config{true, edge, fps};
            recorder.setConfig(config);
            const auto dir = work.filePath(QStringLiteral("mode-%1-%2/recon_png").arg(edge).arg(fps));
            recorder.submitFrame({3, round}, dir, QStringLiteral("probe"), image532, image1064, true);
            const auto result = receipts.wait(round++);
            require(result.config == config, "recorded preset differs");
            const auto decoded = checkPair(decoder, result);
            require(decoded[1].lastLuma > decoded[0].lastLuma + 80, "wavelengths did not keep independent pixels");
            std::cout << "PASS MF decoded " << edge << "x" << edge << " @ " << fps
                      << " fps, both H.264 streams, " << decoded[0].frames << " frame each\n";
        }
    }
    require(recorder.shutdown(3000), "preset test shutdown");
}

void verifyWallClock(Decoder& decoder, const QTemporaryDir& work, int fps)
{
    Receipts receipts;
    RingVideoRecorder recorder(receipts.callback());
    recorder.setConfig({true, 640, fps});
    const auto a = gradient(960, 944, 18);
    const auto b = gradient(960, 944, 42);
    const auto finalA = gradient(960, 944, 176);
    const auto finalB = gradient(960, 944, 203);
    const auto dir = work.filePath(QStringLiteral("wall-%1/recon_png").arg(fps));
    const Round round{4, quint64(fps)};
    const auto start = Clock::now();
    recorder.submitFrame(round, dir, {}, a, b, false);
    for (int index = 1; index <= 3; ++index) {
        std::this_thread::sleep_until(start + 180ms * index);
        recorder.submitFrame(round, dir, {}, a, b, false);
    }
    std::this_thread::sleep_until(start + 720ms);
    recorder.submitFrame(round, dir, {}, finalA, finalB, true);
    const auto result = receipts.wait();
    require(recorder.shutdown(3000), "wall-clock shutdown");
    const auto decoded = checkPair(decoder, result);
    const auto expected = result.wallDurationMs * fps / 1000;
    require(result.inputFrames == 5 && expected >= 20 && std::abs(decoded[0].frames - expected) <= 3 &&
            decoded[0].frames == decoded[1].frames, "wall-clock frame count differs");
    for (const auto& video : decoded)
        require(video.lastLuma > video.firstLuma + 100, "terminal image is absent from the last decoded frame");
    std::cout << "PASS wall-clock " << fps << " fps, " << result.wallDurationMs << " ms, "
              << result.inputFrames << " inputs -> " << decoded[0].frames
              << " decoded frames per wavelength, terminal pixels confirmed\n";
}

void verifyRoundRoutingAndPressure(Decoder& decoder, const QTemporaryDir& work)
{
    const QDir root(work.filePath("auto"));
    require(QDir().mkpath(root.path()), "auto directory fixture");
    paimage::AutoSaveRoundCoordinator coordinator;
    int events = 0;
    coordinator.setEventSink([&](const auto&) { ++events; });
    coordinator.configure(root.path(), 0);
    const auto first = coordinator.beginSession(5);
    require(first.committed && coordinator.peekRoundDirectory(5, 0) == first.directory, "bind round zero");

    Receipts receipts;
    RingVideoRecorder recorder(receipts.callback());
    const RingVideoConfig firstConfig{true, 640, 24};
    const RingVideoConfig secondConfig{true, 960, 30};
    recorder.setConfig(firstConfig);
    const auto a = gradient(640, 640, 20);
    const auto terminal = gradient(640, 640, 180);
    const auto oldRecon = QDir(first.directory).filePath("recon_png");
    for (int index = 0; index < 2000; ++index)
        recorder.submitFrame({5, 0}, oldRecon, {}, a, a, false);

    recorder.setConfig(secondConfig);
    const auto count = coordinator.commitBoundary(5, 1, paimage::AutoSaveBoundaryKind::Count, "test");
    require(count.committed && coordinator.currentGeneration() == count.newSessionGen, "count boundary rotated");
    const auto beforePeek = events;
    const auto old = coordinator.peekRoundDirectory(5, 0);
    const auto next = coordinator.peekRoundDirectory(5, 1);
    require(old == first.directory && next == count.directory && old != next &&
            coordinator.peekRoundDirectory(5, 2).isEmpty() && events == beforePeek &&
            coordinator.currentGeneration() == count.newSessionGen, "quiet immutable binding lookup");
    require(coordinator.resolveRound(5, 2).failed && events == beforePeek + 1,
            "video lookup suppressed the authoritative missing-binding diagnostic");
    recorder.boundarySink()({5,0},"count_boundary",Clock::now());
    std::this_thread::sleep_for(80ms);
    recorder.submitFrame({5, 0}, QDir(old).filePath("recon_png"), {}, terminal, terminal, true);
    recorder.submitFrame({5, 1}, QDir(next).filePath("recon_png"), {}, terminal, a, false);
    recorder.finalizeRound({5, 1});
    const auto oldResult = receipts.wait(0);
    const auto nextResult = receipts.wait(1);
    require(oldResult.round == Round{5, 0} && oldResult.config == firstConfig &&
            oldResult.inputFrames == 2001 && oldResult.overwrittenInputFrames > 0 &&
            oldResult.tracks[0].path.contains("_session5_round0_") && oldResult.directory == oldRecon,
            "old round lost its terminal, config or directory");
    require(nextResult.round == Round{5, 1} && nextResult.config == secondConfig &&
            nextResult.tracks[0].path.contains("_session5_round1_") &&
            nextResult.directory == QDir(next).filePath("recon_png"), "new round used stale binding");
    const auto oldPair = checkPair(decoder, oldResult);
    require(oldPair[0].lastLuma > 140 && oldPair[1].lastLuma > 140, "flood dropped the terminal pixels");
    checkPair(decoder, nextResult);

    recorder.submitFrame({5, 2}, work.filePath("disable-while-active/recon_png"), {}, a, a, false);
    recorder.setConfig({false, 960, 30});
    const auto disabled = receipts.wait(2);
    require(!nextResult.saved() && !nextResult.terminal,"missing terminal must be partial");
    require(disabled.reason == "recording_disabled" && !disabled.saved() && recorder.shutdown(3000),
            "disable did not close the round");
    checkPair(decoder, disabled);
    std::cout << "PASS " << oldResult.overwrittenInputFrames
              << " coalesced previews under 2000 submissions, late CountBoundary terminal kept its old directory, "
                 "next-round config, timeout seal and disable seal confirmed\n";
}
void verifyInputFences(Decoder& decoder,const QTemporaryDir& work)
{
    const auto a=gradient(640,640,20), b=gradient(640,640,180);
    const Round old{31,0}, after{32,0};
    Receipts receipts;
    RingVideoRecorder recorder(receipts.callback());
    recorder.setConfig({true,640,24});
    const auto oldDir=work.filePath("measure-stop-old");
    const auto newDir=work.filePath("measure-stop-next");
    recorder.beginMeasurement(31);
    require(recorder.submitFrame(old,oldDir,{},a,a,false), "open old recording");
    const auto oldInstance=recorder.openInstance(old);
    recorder.endMeasurement(31);
    require(oldInstance && recorder.openInstance(old)==oldInstance &&
            !recorder.submitFrame(old,oldDir,{},a,a,false) &&
            !recorder.submitFrame({31,1},oldDir,{},b,a,true),
            "local fence closes ordinary admission without killing the old terminal slot");
    recorder.beginMeasurement(32);
    require(recorder.submitFrame(after,newDir,{},a,b,false), "begin next session during old closure");
    require(!recorder.deliverTerminal(old,oldInstance+1,b,a) &&
            recorder.deliverTerminal(old,oldInstance,b,a),
            "only the old exact instance can settle after quick restart");
    recorder.suspendImaging(after);
    const auto nextInstance=recorder.openInstance(after);
    require(nextInstance && !recorder.submitFrame(after,newDir,{},a,b,true) &&
            recorder.deliverTerminal(after,nextInstance,b,a),
            "imaging unsubscribe permits only its already-open pair's terminal");
    const auto x=receipts.wait(0), y=receipts.wait(1);
    require(x.round==old && x.directory==oldDir && x.terminal && y.round==after &&
            y.directory==newDir && y.terminal && x.instance<y.instance,
            "settlement did not retarget the next recording");
    checkPair(decoder,x); checkPair(decoder,y);
    require(!recorder.deliverTerminal(old,oldInstance,b,a) && recorder.shutdown(3000),
            "settled terminal cannot reopen");
    std::cout << "PASS raw STOP and imaging OFF leave bounded exact-instance terminal delivery\\n";
}

void verifyEndConditions(Decoder& decoder,const QTemporaryDir& work)
{
    const auto a=gradient(640,640,20), b=gradient(640,640,180);
    for (int mode=0;mode<=4;++mode) {
        Receipts receipts;
        RingVideoRecorder recorder(receipts.callback());
        recorder.setConfig({true,640,24});
        recorder.beginMeasurement(8);
        auto notify=recorder.boundarySink();
        const Round id{8,0};
        const auto folder=work.filePath(QString("end-%1").arg(mode));
        require(recorder.submitFrame(id,folder,{},a,a,false,mode==3),"admit end test");
        notify({7,0},"old_session",Clock::now());
        if (mode==0) notify(id,"imaging_input_limit",Clock::now());
        if (mode==1) recorder.missFrame(id,true);
        if (mode==2) {
            recorder.setConfig({false,640,24}); recorder.setConfig({true,640,24});
            require(!recorder.submitFrame(id,folder,{},b,b,true),"same round may not reopen");
        }
        if (mode==3) require(recorder.submitFrame(id,folder,{},b,b,true),"partial terminal");
        // mode 4 has no boundary or next input: only the independent idle cap.
        auto r=receipts.wait();
        require(r.publishedPair() && !r.saved() && r.instance && r.round==id,"partial pair misclassified");
        require(r.tracks[0].duration100ns==r.tracks[0].frames*10000000/24,"receipt PTS");
        if(mode==0) require(r.reason=="imaging_input_limit" && r.wallDurationMs<1000,"gate moved cutoff");
        if(mode==4) require(r.reason=="idle_limit" && r.wallDurationMs<=8000,"missing idle cap");
        checkPair(decoder,r);
        require(recorder.shutdown(3000),"partial shutdown");
    }
    for (int phase=1;phase<=5;++phase) {
        Receipts receipts;
        RingVideoRecorder recorder(receipts.callback());
        recorder.setConfig({true,640,24});
        recorder.injectFailure(phase,0,phase==5 ? 3400 : 0);
        recorder.submitFrame({9,0},work.filePath(QString("fail-%1").arg(phase)),{},a,b,phase!=4);
        if (phase==5) require(!recorder.shutdown(3000),"blocked WriteSample false shutdown confirmation");
        auto r=receipts.wait();
        if (phase<=4) require(!r.saved() && !r.publishedPair(),"failed pair marked saved");
        if (phase==5) require(!r.saved() && r.unconfirmed,"late completion hid grace timeout");
        if (phase<=3) {
            require(r.tracks[1].published && !r.tracks[0].published,"other track lost");
            decoder.decode(r.tracks[1],r.config);
        }
        if (phase==3) require(r.tracks[0].finalized && QFile::exists(r.tracks[0].retainedTemp),
                              "MoveFile-only failure lost finalized temp");
        if (phase==2) require(!r.tracks[0].finalized,"Finalize failure marked finalized");
        if (phase==4) {
            require(r.unconfirmed && r.reason=="worker_exception_unconfirmed",
                    "uncaught recording exception needs its own receipt");
            recorder.injectFailure(0);
            const auto folder=work.filePath("worker-recovered");
            require(!recorder.submitFrame({9,0},folder,{},a,b,true),"failed round reopened");
            require(recorder.submitFrame({9,1},folder,{},a,b,true),"same recorder refused next round");
            const auto recovered=receipts.wait(1);
            require(recovered.saved() && recovered.round==Round{9,1} && recovered.instance>r.instance,
                    "next recording failed after worker exception");
            const auto pair=checkPair(decoder,recovered);
            require(pair[0].lastLuma<100 && pair[1].lastLuma>140,"recovered terminal tracks swapped");
            recorder.setConfig({false,640,24}); recorder.setConfig({true,640,24});
            require(!recorder.submitFrame({9,0},folder,{},a,a,true),"disable erased a failed tombstone");
        }
        require(recorder.shutdown(3000),"failure cleanup");
        require(receipts.count()==std::size_t(phase==4 ? 2 : 1),"duplicate or missing result");
    }
    std::cout<<"PASS gate/idle/terminal loss, old source, mid-start, disable, write/finalize/move, worker failure and shutdown grace\n";
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        if (argc==6 && app.arguments()[1]=="--decode") {
            Decoder decoder;
            RingVideoRecorder::TrackResult track;
            track.path=app.arguments()[2];
            track.frames=app.arguments()[3].toLongLong();
            RingVideoConfig config{true,app.arguments()[4].toInt(),app.arguments()[5].toInt()};
            const auto result=decoder.decode(track,config);
            std::cout<<"PASS decoded all "<<result.frames<<" frames, H.264 NV12 CFR incl. PTS=0\n";
            return 0;
        }
        const QTemporaryDir work;
        require(work.isValid(), "cannot create temp directory");
        require(RingVideoRecorder::verifyCapacityReceipts(), "misattributed video queue overflow");
        verifyConfigAndIsolation(work);
        verifyFailures(work);
        Decoder decoder;
        verifyModes(decoder, work);
        verifyWallClock(decoder, work, 30);
        verifyWallClock(decoder, work, 60);
        verifyRoundRoutingAndPressure(decoder, work);
        verifyInputFences(decoder,work);
        verifyEndConditions(decoder,work);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL ring_video_recorder_test: " << error.what() << '\n';
        return 1;
    }
}
