// ring_svc_selftest — M3 环形链路自检（8 通道扇区模型）
// 用 14.dat 合成 8 通道数据：单探测器 A-line 按角度扇区连续切分给各通道
// （通道 s 取文件内角度落在其扇区的连续 K 根 A-line），构造 trigger-major
// 原始块并附带每根 A-line 的通道号与角度，经共享内存+ZMQ 驱动 ImagingSvc
// 环形重建，逐块保存 wl1/wl2 帧供对照。多通道模拟要求 360° 数据集。
#include "ImagingSharedMemory.h"
#include "RingShmObservability.h"
#include "RingNativeMapping.h"
#include "RingTerminalSnapshot.h"
#include "RingBlockAssembler.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSharedMemory>
#include <QThread>

#include <zmq.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {
constexpr int kPort = 5555;
constexpr int kTimeoutMs = 20000;

std::string argStr(const std::vector<std::string>& args, const std::string& key,
                   const std::string& def = "") {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == key) return args[i + 1];
    return def;
}
int argInt(const std::vector<std::string>& args, const std::string& key, int def) {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == key) return std::stoi(args[i + 1]);
    return def;
}
double argDouble(const std::vector<std::string>& args, const std::string& key, double def) {
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == key) return std::stod(args[i + 1]);
    return def;
}

bool sendJson(zmq::socket_t& sock, const QJsonObject& obj) {
    const QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    zmq::message_t msg(static_cast<size_t>(data.size()));
    std::memcpy(msg.data(), data.constData(), static_cast<size_t>(data.size()));
    try {
        // cppzmq reports EAGAIN as an empty optional, not necessarily an exception.
        return static_cast<bool>(sock.send(msg, zmq::send_flags::dontwait));
    } catch (...) {
        return false;
    }
}

bool readColumn(const std::string& path, int sampDepth, int col0,
                std::vector<double>& col) {
    col.resize(sampDepth);
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(static_cast<std::streamoff>(col0) * sampDepth * 8);
    f.read(reinterpret_cast<char*>(col.data()),
           static_cast<std::streamsize>(sampDepth * 8));
    return f.good() || f.gcount() == static_cast<std::streamsize>(sampDepth * 8);
}

bool saveRaw(const std::string& path, const std::vector<float>& data) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size() * sizeof(float)));
    return f.good();
}
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const std::vector<std::string> args(argv + 1, argv + argc);

    const std::string dataPath = argStr(args, "--data");
    const int id = argInt(args, "--id", 11);
    const double gridMm = argDouble(args, "--grid-mm", 0.1);
    const int perChBlock = argInt(args, "--block", 200);      // 每通道每块 A-line 数
    const int chMask = argInt(args, "--channels", 0xFF);      // 勾选通道位图
    const double sectorStart = argDouble(args, "--sector-start", 180.0);
    const int sectorCcw = argInt(args, "--sector-ccw", 1);
    const std::string outDir = argStr(args, "--out", "ring_svc_out");
    const std::string svcPath = argStr(args, "--svc");
    const std::string sosRadiiMm = argStr(args, "--sos-radii-mm");   // 空=单一声速
    const std::string sosSpeeds = argStr(args, "--sos", "1490,1540");
    const double timeoutResetSec = argDouble(args, "--timeout-reset", 0.0);
    const int identityJumpAt = argInt(args, "--identity-jump-at", -1);
    const int dropBlock = argInt(args, "--drop-block", -1);   // >=0：确定性不提交该全局块（模拟 SHM latest-wins / notification gap 丢失）
    const bool noLaunch = argInt(args, "--no-launch", 0) != 0;      // svc 由外部启动（沙箱环境用）
    const std::string radiusPerChMm = argStr(args, "--radius-per-ch");  // 空=统一半径；8 个毫米值逗号分隔
    const bool splice = argInt(args, "--splice", 0) != 0;          // 1=拼接模式（需配准模式）
    const double spliceBlendDeg = argDouble(args, "--splice-blend", 0.0);  // 拼接羽化宽度（°）
    const std::string sysDelayPerCh = argStr(args, "--sys-delay-per-ch");   // 空=各通道统一默认
    const bool exactFbp=argInt(args,"--exact-fbp",0)!=0;
    const std::string timevarMode = argStr(args, "--timevar-lowpass");
    const std::string timevarBackend=argStr(args,"--timevar-backend","auto");
    const std::string fbpPreprocessBackend=argStr(args,"--fbp-preprocess-backend","auto");
    const double fbpShift=argDouble(args,"--fbp-shift",0.0);
    const int roundsArg = argInt(args, "--rounds", 2);
    const int benchmarkBlocks = argInt(args,"--benchmark-blocks",0);
    const int frameTimeoutMs = argInt(args,"--frame-timeout-ms",kTimeoutMs);
    if(frameTimeoutMs<1) { std::fprintf(stderr,"--frame-timeout-ms must be positive\n"); return 2; }

    const bool synthetic = argInt(args,"--synthetic",0) != 0;
    const bool noSave = argInt(args,"--no-save",0) != 0;
    if(benchmarkBlocks<0 || (benchmarkBlocks>0 &&
       (!synthetic || identityJumpAt>0 || dropBlock>=0 || timeoutResetSec>0))) {
        std::fprintf(stderr,"--benchmark-blocks is only for uninterrupted synthetic full-block timing\n"); return 2;
    }
    if ((!synthetic && dataPath.empty()) || svcPath.empty()) {
        std::fprintf(stderr,
            "usage: ring_svc_selftest --data <11.dat> --svc <ImagingSvc.exe> "
            "[--id 11] [--grid-mm 0.1] [--block 200] [--channels 255] "
            "[--sector-start 180] [--sector-ccw 0|1] [--out <dir>] "
            "[--radius-per-ch 6.57,6.55,...] [--splice 1] [--splice-blend 1.5] "
            "[--sos-radii-mm 3] [--sos 1490,1540] "
            "[--sys-delay-per-ch d0w1,d0w2,d1w1,d1w2,...] "
            "[--identity-jump-at N] [--drop-block N] "
            "[--exact-fbp 1] [--mask-length N] [--benchmark-blocks N] [--frame-timeout-ms 20000] [--timevar-lowpass off|on|high] [--fbp-preprocess-backend auto|cuda|staged] [--rounds N] [--synthetic 1] [--samples N] [--no-save 1]\n");
        return 2;
    }
    if (sectorCcw != 0 && sectorCcw != 1) {
        std::fprintf(stderr, "--sector-ccw must be 0 (screen CCW) or 1 (screen CW)\n");
        return 2;
    }
    if (!timevarMode.empty() && timevarMode != "off" && timevarMode != "on" && timevarMode != "high") {
        std::fprintf(stderr,"--timevar-lowpass must be off|on|high\n"); return 2;
    }
    if (roundsArg < 1) {
        std::fprintf(stderr, "--rounds must be >= 1\n");
        return 2;
    }

    if (dropBlock >= 0 && (identityJumpAt > 0 || timeoutResetSec > 0.0)) {
        std::fprintf(stderr, "--drop-block cannot combine with --identity-jump-at/--timeout-reset\n");
        return 2;
    }

    if (splice && radiusPerChMm.empty()) {
        std::fprintf(stderr, "--splice requires --radius-per-ch (multiRadius mode)\n");
        return 2;
    }
    if (spliceBlendDeg < 0.0) {
        std::fprintf(stderr, "--splice-blend must be >= 0\n");
        return 2;
    }

    int channels[8] = {0};
    int cnt = 0;
    for (int c = 0; c < 8; ++c)
        if (chMask & (1 << c)) { channels[c] = 1; ++cnt; }
    if (cnt == 0) { std::fprintf(stderr, "no channel selected\n"); return 2; }
    if (perChBlock < 2 || perChBlock % 2 != 0) {
        std::fprintf(stderr, "block must be positive even\n");
        return 2;
    }
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    if (ec) {
        std::fprintf(stderr, "create out dir failed: %s\n", ec.message().c_str());
        return 2;
    }

    const int sampDepth = argInt(args,"--samples",4000);
    if (sampDepth < 400 || sampDepth > 1048576) return 2;
    const int wlOffset = (id == 11) ? 151 : 301;
    const int alinesPerFrame = (id == 11) ? 4000 : 8000;      // 双波长合计
    const int sysDelay1 = (id == 11) ? 171 : 358;
    const int sysDelay2 = (id == 11) ? 184 : 371;
    const double radius = 6.57e-3;
    const double coverageDeg = (id == 11) ? 180.0 : 360.0;
    const double fovDeg = coverageDeg;

    const int nWlFrame = alinesPerFrame / 2;                  // 单波长总 A-line 数
    const int K = nWlFrame / cnt;                              // 每通道每波长每圈 A-line 数
    if (K < 2) { std::fprintf(stderr, "K too small: %d\n", K); return 2; }
    if (cnt > 1 && coverageDeg < 359.9999) {
        std::fprintf(stderr,
            "multi-channel simulation requires a 360-degree dataset (use --id 14)\n");
        return 2;
    }
    if (K % (perChBlock / 2) != 0) {
        std::fprintf(stderr,
            "K=%d not divisible by perChBlock/2=%d; choose --block so that K*2 %% block == 0\n",
            K, perChBlock / 2);
        return 2;
    }
    const int nBlocks = K / (perChBlock / 2);                  // 每波长每通道块数
    if (dropBlock >= 0 && (dropBlock >= nBlocks - 1)) {
        // 只丢第 0 轮的中间块：丢 final 块是另一种语义（无 source end），
        // 由 UI/服务确定性测试覆盖，不在本自检范围内。
        std::fprintf(stderr, "--drop-block must select a non-final block of round 0 (0..%d)\n",
                     nBlocks - 2);
        return 2;
    }
    const int alines = cnt * perChBlock;
    const int blockSize = sampDepth * alines;
    const int nx = static_cast<int>(std::ceil(0.036 / (gridMm * 1e-3)));
    const int frameSize = nx * nx;
    const double sectorWidth = (coverageDeg >= 359.9999) ? 360.0 / cnt : coverageDeg;
    const double step = sectorWidth / K;

    // ZMQ + 共享内存
    zmq::context_t ctx(1);
    zmq::socket_t sock(ctx, zmq::socket_type::pair);
    try {
        sock.bind("tcp://127.0.0.1:" + std::to_string(kPort));
    } catch (const zmq::error_t& e) {
        std::fprintf(stderr, "ZMQ bind failed: %s\n", e.what());
        return 2;
    }

    ring_input::NativeMapping shm;
    ring_input::Mutex inputMutex, outputMutex(ring_input::kOutputMutexName);
    ring_input::Mutex terminalMutex(ring_terminal::kMutexName);
    ring_snapshot::Layout terminalLayout;
    if (!ring_snapshot::checkedLayout(blockSize, alines, frameSize, terminalLayout)) return 2;
    const size_t shmBytes = ring_terminal::mappingSize(terminalLayout);
    if (shm.create(shmBytes) != ring_input::Result::Ok) { std::fprintf(stderr, "ring shm create failed\n"); return 2; }
    std::memset(shm.data(), 0, shmBytes);
    auto* hdr = static_cast<RingImagingShmHeader*>(shm.data());
    hdr->magic = 0x52494E47;
    hdr->version = 3;   // 方案A：显示区=全分辨率区，display 字段与 v2 强校验一致
    hdr->block_size = static_cast<uint32_t>(blockSize);
    hdr->frame_size = static_cast<uint32_t>(frameSize);
    hdr->alines = static_cast<uint32_t>(alines);
    hdr->nx = static_cast<uint16_t>(nx);
    hdr->ny = static_cast<uint16_t>(nx);
    hdr->display_nx = static_cast<uint16_t>(nx);
    hdr->display_ny = static_cast<uint16_t>(nx);
    hdr->display_frame_size = static_cast<uint32_t>(frameSize);
    hdr->snapshot_step = 1;
    hdr->flags = ring_terminal::kFlag;
    uint64_t epoch = 1, publication = 0;
    if (ring_input::initialize(inputMutex, shm.data(), shm.capacity(), epoch, 20) != ring_input::Result::Ok) return 2;

    QProcess svc;
    if (!noLaunch) {
        svc.setProcessChannelMode(QProcess::ForwardedChannels);
        svc.start(QString::fromStdString(svcPath), QStringList());
        if (!svc.waitForStarted(10000)) { std::fprintf(stderr, "ImagingSvc start failed\n"); return 2; }
        QThread::msleep(500);
    } else {
        // 外部启动的 svc 早已 connect；等待其 ZMQ 重连到本端 bind 完成，
        // 否则连接建立前的 configure 会被丢弃导致 svc 不响应。
        QThread::msleep(1500);
    }

    auto exitWithCleanup = [&](int code) {
        if (!noLaunch && svc.state() != QProcess::NotRunning) {
            svc.terminate();
            if (!svc.waitForFinished(1500)) { svc.kill(); svc.waitForFinished(1500); }
        }
        std::exit(code);
    };

    QJsonObject ring;
    ring["sampDepth"] = sampDepth;
    ring["exactFbp"]=QJsonObject{{"enabled",exactFbp},{"invert",true},{"median",true}};
    QJsonArray shiftOffsets;
    for(int c=0;c<8;++c)shiftOffsets.append(QJsonArray{fbpShift,fbpShift});
    auto exactSettings=ring["exactFbp"].toObject();exactSettings["delayOffsetSamples"]=shiftOffsets;
    ring["exactFbp"]=exactSettings;
    ring["timevarBackend"]=QString::fromStdString(timevarBackend);
    ring["fbpPreprocessBackend"]=QString::fromStdString(fbpPreprocessBackend);
    ring["reconDepth"] = sampDepth;
    ring["alinesPerFrame"] = alinesPerFrame;
    ring["alinesPerBlock"] = perChBlock;
    ring["shiftWL2"] = 1;
    ring["daqHz"] = 250e6;
    ring["radius"] = radius;
    // 多扫描半径配准：--radius-per-ch "r0,r1,..."（毫米）时下发逐通道半径
    {
        std::vector<double> rpc;
        size_t pos = 0;
        while (pos <= radiusPerChMm.size()) {
            const size_t comma = radiusPerChMm.find(',', pos);
            const std::string tok = radiusPerChMm.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!tok.empty()) rpc.push_back(std::stod(tok) * 1e-3);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        if (!rpc.empty()) {
            ring["multiRadius"] = 1;
            QJsonArray rpcArr;
            for (size_t i = 0; i < 8; ++i)
                rpcArr.append(i < rpc.size() ? rpc[i] : rpc.back());
            ring["radiusPerChannel"] = rpcArr;
        }
    }
    ring["spliceMode"] = splice ? 1 : 0;
    ring["spliceBlendDeg"] = splice ? spliceBlendDeg : 0.0;
    QJsonArray speeds;
    {
        size_t pos = 0;
        while (pos <= sosSpeeds.size()) {
            const size_t comma = sosSpeeds.find(',', pos);
            const std::string tok = sosSpeeds.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!tok.empty()) speeds.append(std::stod(tok));
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    ring["soundSpeeds"] = speeds;
    QJsonArray radii;
    {
        size_t pos = 0;
        while (pos <= sosRadiiMm.size()) {
            const size_t comma = sosRadiiMm.find(',', pos);
            const std::string tok = sosRadiiMm.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!tok.empty()) radii.append(std::stod(tok) * 1e-3);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    ring["soundSpeedRadii"] = radii;
    ring["soundSpeedRadiiCount"] = static_cast<int>(radii.size());
    ring["fov"] = 36e-3;
    ring["gridSize"] = gridMm * 1e-3;
    ring["fovDeg"] = fovDeg;
    ring["fovTheta0Deg"] = 0.0;
    ring["interpolation"] = 0;
    ring["dbrSigRemove"] = 1;
    ring["maskLength"] = std::max(0, argInt(args,"--mask-length",20));
    ring["delayCut"] = 1;
    ring["singalImpair"] = 0;
    QJsonArray imv; imv.append(2000.0); imv.append(400.0);
    ring["imValue"] = imv;
    QJsonArray sd; sd.append(sysDelay1); sd.append(sysDelay2);
    ring["sysDelay"] = sd;   // 旧协议兼容字段
    QJsonArray sdCh;
    if (!sysDelayPerCh.empty()) {
        std::vector<int> sdAll;
        size_t pos = 0;
        while (pos <= sysDelayPerCh.size()) {
            const size_t comma = sysDelayPerCh.find(',', pos);
            const std::string tok = sysDelayPerCh.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos);
            if (!tok.empty()) sdAll.push_back(std::stoi(tok));
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        if (sdAll.size() != 16) {
            std::fprintf(stderr, "--sys-delay-per-ch requires 16 comma-separated ints "
                                 "(d0w1,d0w2,...,d7w1,d7w2)\n");
            return 2;
        }
        for (int c = 0; c < 8; ++c) {
            QJsonArray pair; pair.append(sdAll[2 * c]); pair.append(sdAll[2 * c + 1]);
            sdCh.append(pair);
        }
    } else {
        for (int c = 0; c < 8; ++c) {
            QJsonArray pair; pair.append(sysDelay1); pair.append(sysDelay2);
            sdCh.append(pair);
        }
    }
    ring["sysDelayPerChannel"] = sdCh;   // [8][2]：每通道双波长延时截断
    QJsonArray chArr;
    for (int c = 0; c < 8; ++c) chArr.append(channels[c]);
    ring["enabledChannels"] = chArr;
    ring["enabledChannelCount"] = cnt;
    ring["alinesPerChannelPerBlock"] = perChBlock;
    ring["alinesPerChannelPerFrame"] = K;
    ring["sectorStartDeg"] = sectorStart;
    ring["sectorCcw"] = sectorCcw;
    ring["triggerWlOdd"] = 1;

    QJsonObject timevar;
    timevar["enabled"] = timevarMode == "on" || timevarMode == "high";
    if (timevarMode == "high") {
        timevar["windowLength"] = 256;
        timevar["overlapRatio"] = 0.75;
        timevar["fftLength"] = 256;
    }
    ring["timevarLowpass"] = timevar;
    QJsonObject params;
    params["imagingMode"] = "ring";
    params["ringInputProtocolVersion"] = 3;
    params["ring"] = ring;
    // PAIR 未连接时 dontwait send 会 EWOULDBLOCK：以“可写”为 svc ZMQ 就绪信号，
    // 冷启动（如 Defender 首扫新构建 exe）时反复尝试，避免 configure 被静默丢弃。
    bool configured = false;
    for (int attempt = 0; attempt < 50 && !configured; ++attempt) {
        configured = sendJson(sock, {{"cmd", "configure"}, {"params", params}});
        if (!configured) QThread::msleep(200);
    }
    if (!configured) {
        std::fprintf(stderr, "ImagingSvc never accepted configure (ZMQ pair)\n");
        return 2;
    }
    if(exactFbp){
        // Match production: acquisition submissions start only after preparation.
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(frameTimeoutMs);
        bool ready=false;
        while(std::chrono::steady_clock::now()<deadline){
            QCoreApplication::processEvents();
            zmq::message_t reply;
            if(sock.recv(reply,zmq::recv_flags::dontwait)){
                const auto obj=QJsonDocument::fromJson(QByteArray(static_cast<const char*>(reply.data()),int(reply.size()))).object();
                if(obj["cmd"].toString()=="ring_fbp_configured"){ready=true;std::printf("[selftest] FBP preparation ready\n");std::fflush(stdout);break;}
                if(obj["cmd"].toString()=="error"){
                    std::fprintf(stderr,"FBP prepare error: %s\n",QJsonDocument(obj).toJson().constData());return 2;
                }
            }
            QThread::msleep(5);
        }
        if(!ready){std::fprintf(stderr,"FBP prepare acknowledgement timeout\n");return 2;}
    }else QThread::msleep(50);
    sendJson(sock, {{"cmd", "start"}});
    QThread::msleep(200);

    // 阶段B链路：用 RingBlockAssembler 按“每通道每触发”喂入（模拟真实采集
    // UDP 到达顺序），组满 perChBlock 根后回调提交环形块驱动重建。
    std::vector<int> selIdx(8, -1);
    int si = 0;
    for (int c = 0; c < 8; ++c) if (channels[c]) selIdx[c] = si++;

    double totalMs = 0.0;
    std::vector<float> lastWl1, lastWl2;   // 逐块对比缓存
    std::vector<float> firstWl1, firstWl2;
    // 预算测试扩展：逐圈 wall（首块 submitWallUs → round_complete）与观测 kind 计数
    std::uint64_t currentRoundGen = 0;
    bool haveRoundGen = false;
    std::uint64_t roundFirstSubmitUs = 0;
    std::map<std::string, int> obsKindCounts;
    ring_shm_obs::Tracker producerObs;
    producerObs.beginSession();
    std::printf("[selftest] timevar=%s rounds=%d grid_mm=%.4f block=%d channels=0x%X\n",
                timevarMode.empty() ? "unset" : timevarMode.c_str(),
                roundsArg, gridMm, perChBlock, chMask);
    QJsonObject lastObservation;
    QJsonObject mismatchObservation;
    int mismatchCount = 0;
    RingBlockAssembler assembler;
    paimage::RoundIdentity baselineRound;
    int baselineSeq = 0;
    assembler.setBlockCallback([&](std::vector<float> &&raw, std::vector<float> &&angles,
                                   std::vector<uint8_t> &&chIds, int blockSeq,
                                   const paimage::RoundIdentity &round, bool sourceRoundComplete) {
        const auto t0 = std::chrono::steady_clock::now();
        if (baselineRound.valid() && round < baselineRound) {
            std::fprintf(stderr, "stale round in assembler callback\n"); exitWithCleanup(2);
        }
        if (round != baselineRound) { baselineRound = round; baselineSeq = blockSeq; }
        if (blockSeq < baselineSeq) {
            std::fprintf(stderr, "backwards block sequence in assembler callback\n"); exitWithCleanup(2);
        }
        const auto roundBlockIndex = static_cast<uint32_t>(blockSeq - baselineSeq);
        if (blockSeq == dropBlock) {
            // 确定性丢块：不写 SHM、不发通知、不等快照。模拟生产链路的
            // SHM latest-wins / notification gap——svc 永远收不到该块，
            // 但本轮后续块（含 source-final 块）仍会到达。
            std::printf("[selftest] deterministically dropping block %d before submit\n",
                        blockSeq);
            return;
        }
        const uint64_t submitWallUs = ring_shm_obs::wallNowUs();
        if (!haveRoundGen || round.roundGeneration != currentRoundGen) {
            currentRoundGen = round.roundGeneration;
            haveRoundGen = true;
            roundFirstSubmitUs = submitWallUs;
        }
        ++publication;
        const ring_input::Identity identity{epoch, publication, round.measurementSession, round.roundGeneration,
                                            submitWallUs, static_cast<uint32_t>(blockSeq), sectorCcw, sourceRoundComplete, roundBlockIndex};
        if (ring_input::publish(inputMutex, shm.data(), shm.capacity(), identity,
                                raw.data(), angles.data(), chIds.data(), 20) != ring_input::Result::Ok) {
            std::fprintf(stderr, "input publish failed\n"); exitWithCleanup(2);
        }
        const auto producerEvent = producerObs.observeProducerSubmit(0, 0, static_cast<uint32_t>(blockSeq), submitWallUs);
        QJsonObject ready{{"cmd", "ring_block_ready"}, {"input_epoch", QString::number(epoch)},
                          {"publication_id", QString::number(publication)}};
        if (!sendJson(sock, ready)) { std::fprintf(stderr, "input notification failed\n"); exitWithCleanup(2); }

        // 丢块轮的 final 块：svc 实际消费块数 < 期望块数，round_complete 必须
        // 为 false；其余块保持 sourceRoundComplete 回显。
        const bool expectedComplete = sourceRoundComplete &&
            !(dropBlock >= 0 && blockSeq / nBlocks == 0);
        bool got = false;
        bool identityMatch = false;
        double serviceMs=0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(frameTimeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            zmq::message_t msg;
            while (sock.recv(msg, zmq::recv_flags::dontwait)) {
                const QByteArray data(static_cast<const char*>(msg.data()), static_cast<int>(msg.size()));
                const QJsonObject obj = QJsonDocument::fromJson(data).object();
                const QString cmd = obj["cmd"].toString();
                if (cmd == QStringLiteral("ring_shm_observation")) {
                    lastObservation = obj;
                    ++obsKindCounts[obj.value(QStringLiteral("kind")).toString().toStdString()];
                    if (obj.value(QStringLiteral("kind")).toString() ==
                        QStringLiteral("round_block_count_mismatch")) {
                        ++mismatchCount;
                        mismatchObservation = obj;
                    }
                    continue;
                }
                if (cmd == QStringLiteral("ring_snapshot_ready")) {
                    const auto snapshotIdentity = ring_round_identity::parse(obj);
                    identityMatch = snapshotIdentity.valid &&
                        snapshotIdentity.identity == round &&
                        obj.value(QStringLiteral("round_complete")).isBool() &&
                        obj.value(QStringLiteral("round_complete")).toBool() == expectedComplete;
                    serviceMs=obj["process_us"].toDouble()/1000.0;
                    if(obj.contains("fbp_prepare_us"))
                        std::printf("[fbp-metrics] prepare_us=%.0f\n",obj["fbp_prepare_us"].toDouble());
                    if(obj.contains("fbp_preprocess_us"))
                        std::printf("[fbp-stages] backend=%s preprocess_ms=%.9f accumulate_ms=%.9f fbp_preprocess=%s\n",
                            obj["timevar_backend"].toString().toUtf8().constData(),
                            obj["fbp_preprocess_us"].toDouble()/1000.,obj["fbp_accumulate_us"].toDouble()/1000.,
                            obj["fbp_preprocess_backend"].toString("staged").toUtf8().constData());
                    got = true;
                    break;
                }
            }
            if (got) break;
            QThread::msleep(5);
        }
        if (!got || !identityMatch) {
            std::fprintf(stderr, "timeout at block %d\n", blockSeq);
            exitWithCleanup(2);
        }
        const double snapshotMs = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
        std::printf("[block-timing] submit=%llu roundtrip_ms=%.9f service_ms=%.9f\n",
                    static_cast<unsigned long long>(producerEvent.submitIndex),snapshotMs,serviceMs);
        std::fflush(stdout);
        if (expectedComplete) {
            // 整圈 wall：首块 submitWallUs → round_complete 快照到达
            const double wallMs =
                static_cast<double>(ring_shm_obs::wallNowUs() - roundFirstSubmitUs) / 1000.0;
            std::printf("[round-wall] generation=%llu wall_ms=%.2f blocks=%d\n",
                        static_cast<unsigned long long>(currentRoundGen), wallMs, nBlocks);
        }

        std::vector<float> wl1(frameSize), wl2(frameSize);
        if (expectedComplete) {
            if (terminalMutex.lock(20) != ring_input::Result::Ok) exitWithCleanup(2);
            auto* slot = ring_terminal::oldest(shm.data(), shm.capacity(), terminalLayout);
            if (!slot || slot->submitIndex != producerEvent.submitIndex || slot->round != round) {
                terminalMutex.unlock();
                std::fprintf(stderr, "terminal slot does not own the reported round\n");
                exitWithCleanup(2);
            }
            const auto* pixels = reinterpret_cast<const float*>(slot + 1);
            std::copy_n(pixels, frameSize, wl1.data());
            std::copy_n(pixels + frameSize, frameSize, wl2.data());
            slot->submitIndex = 0;
            terminalMutex.unlock();
        } else {
            if (outputMutex.lock(20) != ring_input::Result::Ok) exitWithCleanup(2);
            auto* h = static_cast<RingImagingShmHeader*>(shm.data());
            const auto* pixels = reinterpret_cast<const float*>(reinterpret_cast<uint8_t*>(h + 1) +
                                                               ringFramesOffset(blockSize, alines));
            std::copy_n(pixels, frameSize, wl1.data());
            std::copy_n(pixels + frameSize, frameSize, wl2.data());
            outputMutex.unlock();
        }

        if (blockSeq > 0) {
            const size_t n = static_cast<size_t>(frameSize);
            double d1 = 0.0, d2 = 0.0;
            for (size_t i = 0; i < n; ++i) {
                d1 = std::max(d1, static_cast<double>(std::fabs(wl1[i] - lastWl1[i])));
                d2 = std::max(d2, static_cast<double>(std::fabs(wl2[i] - lastWl2[i])));
            }
            std::printf("  diff vs prev: wl1=%.6g wl2=%.6g\n", d1, d2);
        }
        lastWl1 = wl1;
        lastWl2 = wl2;
        if (blockSeq == 0) { firstWl1 = wl1; firstWl2 = wl2; }
        if (identityJumpAt > 0 && blockSeq == identityJumpAt) {
            double maxDiff = 0.0;
            for (size_t i = 0; i < wl1.size(); ++i) {
                maxDiff = std::max(maxDiff, double(std::fabs(wl1[i] - firstWl1[i])));
                maxDiff = std::max(maxDiff, double(std::fabs(wl2[i] - firstWl2[i])));
            }
            std::printf("[barrier-test] fresh-round max_pixel_difference=%.9g\n", maxDiff);
            if (!std::isfinite(maxDiff) || maxDiff > 1e-6) {
                std::fprintf(stderr, "cross-round reconstruction contamination\n");
                exitWithCleanup(4);
            }
        }
        if (dropBlock >= 0 && blockSeq == nBlocks) {
            // 丢块轮（round 0）已随 source end 关闭；round 1 首块输入与 round 0
            // 首块相同，其重建必须与干净首图逐像素一致，证明不完整轮没有污染
            // 下一轮、也没有等待“补齐”。
            double maxDiff = 0.0;
            for (size_t i = 0; i < wl1.size(); ++i) {
                maxDiff = std::max(maxDiff, double(std::fabs(wl1[i] - firstWl1[i])));
                maxDiff = std::max(maxDiff, double(std::fabs(wl2[i] - firstWl2[i])));
            }
            std::printf("[completion-test] post-incomplete-round max_pixel_difference=%.9g\n",
                        maxDiff);
            if (!std::isfinite(maxDiff) || maxDiff > 1e-6) {
                std::fprintf(stderr, "incomplete round contaminated the next round\n");
                exitWithCleanup(5);
            }
        }

        char nm[96];
        // 逐圈帧文件带圈号（blockSeq 每圈归零，多圈不互相覆盖）
        std::snprintf(nm, sizeof(nm), "svc_wl1_r%03llu_%03d.raw",
                      static_cast<unsigned long long>(round.roundGeneration),
                      blockSeq + 1);
        if (!noSave && !saveRaw(outDir + "/" + nm, wl1)) {
            std::fprintf(stderr, "write %s failed\n", nm);
            exitWithCleanup(2);
        }
        std::snprintf(nm, sizeof(nm), "svc_wl2_r%03llu_%03d.raw",
                      static_cast<unsigned long long>(round.roundGeneration),
                      blockSeq + 1);
        if (!noSave && !saveRaw(outDir + "/" + nm, wl2)) {
            std::fprintf(stderr, "write %s failed\n", nm);
            exitWithCleanup(2);
        }

        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        totalMs += ms;
        std::printf("block %3d/%d: %.2f ms\n", blockSeq + 1, nBlocks, ms);
    });
    assembler.configure(channels, perChBlock, sampDepth, sectorStart,
                        sectorWidth, step, K, 1, timeoutResetSec, sectorCcw);
    assembler.setTimeoutCallback([&]() {
        // 模拟接收端：触发级超时判定新一圈，通知 svc 清空重建累积
        ++epoch; publication = 0; baselineRound = {}; baselineSeq = 0;
        if (ring_input::reset(inputMutex, shm.data(), shm.capacity(), epoch, 20) != ring_input::Result::Ok ||
            !sendJson(sock, {{"cmd", "ring_reset"}, {"input_epoch", QString::number(epoch)}})) exitWithCleanup(2);
        std::fprintf(stderr, "[selftest] timeout reset fired\n");
    });

    const int nRounds = roundsArg;   // 预算测试用 --rounds 6（第 1 圈预热不计入）；
                                     // 默认 2 保持既有复现行为
    const int nBlocksTotal = benchmarkBlocks>0 ? std::min(nBlocks*nRounds,benchmarkBlocks) : nBlocks*nRounds;
    int resetBase = 0;       // 超时复位后新一圈的数据列基准（模拟重新开始采集）
    std::uint64_t roundGeneration = 0;
    for (int b = 0; b < nBlocksTotal; ++b) {
        if (identityJumpAt > 0 && b == identityJumpAt) {
            // No ring_reset and no prior final marker: only RoundIdentity can
            // discard the partial reconstruction and WL2 cross-block tail.
            resetBase = b;
            ++roundGeneration;
        }
        // 圈中停机模拟：在第 1 圈一半处暂停，验证超时后新触发判定为新一圈
        if (timeoutResetSec > 0.0 && b == nBlocks / 2) {
            resetBase = b;   // 新一圈从该块起，数据列回到 0 基准
            ++roundGeneration;
            std::fprintf(stderr, "[selftest] pausing %.0f ms (simulate mid-round stop)\n",
                         timeoutResetSec * 1000.0 + 500.0);
            QThread::msleep(static_cast<unsigned long>(timeoutResetSec * 1000.0) + 500);
        }
        if (b > resetBase && (b - resetBase) % nBlocks == 0)
            ++roundGeneration;
        const paimage::RoundIdentity round{1, roundGeneration};
        for (int t = 0; t < perChBlock; ++t) {
            const int kInBlock = t / 2;
            const int kGlobal = (b - resetBase) * (perChBlock / 2) + kInBlock;
            const int kRound = kGlobal % K;   // 多圈复用同一组列，角度按每圈 K 回绕
            for (int c = 0; c < 8; ++c) {
                if (!channels[c]) continue;
                const int s = selIdx[c];
                const int wlIdx = s * K + kRound;            // 每波长在全帧内行号
                const int col0 = wlOffset - 1 + 2 * wlIdx + (t % 2);
                std::vector<double> col;
                if (synthetic) {
                    col.resize(sampDepth);
                    for (int i=0;i<sampDepth;++i)
                        col[i]=std::sin(i*.071+col0*.013)+.4*std::cos(i*1.7+col0*.01);
                } else if (!readColumn(dataPath, sampDepth, col0, col)) {
                    std::fprintf(stderr, "read col %d failed\n", col0);
                    return 2;
                }
                std::vector<float> line(sampDepth);
                for (int r = 0; r < sampDepth; ++r)
                    line[r] = static_cast<float>(col[r]);
                assembler.pushChannelLine(c, static_cast<uint16_t>(b * perChBlock + t),
                                          round, line.data(), sampDepth,
                                          (b - resetBase + 1) % nBlocks == 0 && t == perChBlock - 1);
            }
        }
    }

    sendJson(sock, {{"cmd", "stop"}});
    if(benchmarkBlocks>0)
        std::printf("[benchmark] normal stop after %d complete blocks; configured blocks_per_round=%d unchanged\n",nBlocksTotal,nBlocks);
    const auto observationDeadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < observationDeadline) {
        zmq::message_t msg;
        while (sock.recv(msg, zmq::recv_flags::dontwait)) {
            const QByteArray data(static_cast<const char*>(msg.data()), static_cast<int>(msg.size()));
            const QJsonObject obj = QJsonDocument::fromJson(data).object();
            if (obj["cmd"].toString() == QStringLiteral("ring_shm_observation")) {
                lastObservation = obj;
                ++obsKindCounts[obj.value(QStringLiteral("kind")).toString().toStdString()];
                if (obj.value(QStringLiteral("kind")).toString() ==
                    QStringLiteral("round_block_count_mismatch")) {
                    ++mismatchCount;
                    mismatchObservation = obj;
                }
            }
        }
        QThread::msleep(5);
    }
    if (!noLaunch) {
        svc.terminate();
        if (!svc.waitForFinished(3000)) svc.kill();
    }

    if (dropBlock >= 0) {
        // 服务级完成语义验收：中间块丢失、source-final 仍到达时，
        // svc 必须恰好产生一次 round_block_count_mismatch，且携带足够区分
        // “物理轮结束”与“最终图不完整”的机器可读字段。
        const auto mismatchIdentity = ring_round_identity::parse(mismatchObservation);
        const bool fieldsOk = mismatchCount == 1 &&
            mismatchIdentity.valid &&
            mismatchIdentity.identity == paimage::RoundIdentity{1, 0} &&
            mismatchObservation.value(QStringLiteral("blocks_consumed")).toInt() == nBlocks - 1 &&
            mismatchObservation.value(QStringLiteral("expected_blocks")).toInt() == nBlocks &&
            mismatchObservation.value(QStringLiteral("source_round_complete")).toBool() &&
            !mismatchObservation.value(QStringLiteral("reconstruction_complete")).toBool() &&
            mismatchObservation.value(QStringLiteral("physical_phase")).toString() ==
                QStringLiteral("unverified");
        if (!fieldsOk) {
            std::fprintf(stderr,
                "[completion-test] missing/incorrect round_block_count_mismatch: %s\n",
                mismatchObservation.isEmpty()
                    ? "none received"
                    : QJsonDocument(mismatchObservation).toJson(QJsonDocument::Compact).constData());
            return 5;
        }
        std::printf("[completion-test] round_block_count_mismatch fields verified "
                    "(blocks_consumed=%d expected_blocks=%d)\n", nBlocks - 1, nBlocks);
    }

    std::printf("done: channels=%d K=%d rounds=%d blocks=%d total=%.1f ms avg=%.2f ms\n",
                cnt, K, nRounds, nBlocksTotal, totalMs, totalMs / nBlocksTotal);
    std::printf("[RingSHMObs] kinds:");
    if (obsKindCounts.empty()) std::printf(" none");
    for (const auto &kv : obsKindCounts)
        std::printf(" %s=%d", kv.first.c_str(), kv.second);
    std::printf("\n");
    if (!lastObservation.isEmpty()) {
        std::printf("[RingSHMObs] service kind=%s session=%lld epoch=%lld submitted=%lld "
                    "notifications=%lld consumed=%lld mismatch=%lld ready_zero=%lld "
                    "duplicate=%lld gap=%lld avg_queue_us=%.1f avg_copy_us=%.1f avg_process_us=%.1f\n",
                    lastObservation["kind"].toString().toUtf8().constData(),
                    static_cast<long long>(lastObservation["session"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["epoch"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["submitted"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["notifications"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["consumed"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["notify_shm_mismatch"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["ready_zero_before_copy"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["duplicate_shm_seq"].toVariant().toLongLong()),
                    static_cast<long long>(lastObservation["shm_seq_gap"].toVariant().toLongLong()),
                    lastObservation["avg_queue_delay_us"].toDouble(),
                    lastObservation["avg_copy_lock_us"].toDouble(),
                    lastObservation["avg_process_us"].toDouble());
    } else {
        std::fprintf(stderr, "[RingSHMObs] service observation missing\n");
        return 3;
    }
    const auto producerSnapshot = producerObs.snapshot();
    std::printf("[RingSHMObs] producer session=%llu submitted=%llu slot_busy=%llu "
                "last_seq=%u last_interval_us=%llu\n",
                static_cast<unsigned long long>(producerSnapshot.session),
                static_cast<unsigned long long>(producerSnapshot.submitted),
                static_cast<unsigned long long>(producerSnapshot.slotBusyBeforeSubmit),
                producerSnapshot.lastSubmittedSeq,
                static_cast<unsigned long long>(producerSnapshot.lastSubmitIntervalUs));
    return 0;
}
