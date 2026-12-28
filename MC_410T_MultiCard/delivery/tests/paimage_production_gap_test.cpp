#include <winsock2.h>
#include <ws2tcpip.h>
#include "NetworkController.h"
#include "PaimageAcquisition/SourceCore.h"
#include "PaimageAcquisition/Backend.h"
#include <QTemporaryDir>
#include <QFileInfo>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <vector>

// Session B review addenda: deterministic production-seam proof that the
// PAimage ingress (NetworkController -> Backend -> SocketReceiver ->
// SourceCore -> observationSink) accounts full triggerSeq gaps into
// CardStats::missingTriggerCount / packetsDropped with the frozen semantics
// (T100 -> T104 == +3 triggers and +3 * expectedPackets), including
// same-session triggerSeq reset recovery at the frozen back-jump threshold
// 256 aligned with DataProcessor. Loopback UDP only; no hardware claim.
namespace {
void require(bool b,const char* message){if(!b)throw std::runtime_error(message);}
template<class F> bool until(F f){QElapsedTimer timer;timer.start();while(!f()&&timer.elapsed()<5000){QCoreApplication::processEvents();QThread::msleep(1);}return f();}

// One fake acquisition card on loopback: receives the production CONFIG /
// START / STOP wire commands and returns 60-byte config ACKs, so the real
// control transaction and start fence run unmodified.
struct FakeCard {
    SOCKET control=INVALID_SOCKET,sender=INVALID_SOCKET;
    ~FakeCard(){if(control!=INVALID_SOCKET)closesocket(control);if(sender!=INVALID_SOCKET)closesocket(sender);}
    bool open(){
        control=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(control==INVALID_SOCKET)return false;
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(8080);
        inet_pton(AF_INET,"127.0.0.2",&address.sin_addr);
        if(bind(control,reinterpret_cast<sockaddr*>(&address),sizeof(address)))return false;
        DWORD timeout=2000;setsockopt(control,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
        sender=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        return sender!=INVALID_SOCKET;
    }
    paimage::Command readCommand(){
        paimage::Command command{};
        const int n=recv(control,reinterpret_cast<char*>(command.data()),int(command.size()),0);
        require(n==int(command.size()),"production wire command");
        return command;
    }
    void ackConfig(){
        std::vector<unsigned char> ack(60,0);
        sockaddr_in to{};to.sin_family=AF_INET;to.sin_port=htons(8000);inet_pton(AF_INET,"127.0.0.1",&to.sin_addr);
        require(sendto(control,reinterpret_cast<const char*>(ack.data()),int(ack.size()),0,reinterpret_cast<sockaddr*>(&to),sizeof(to))==int(ack.size()),"config ACK send");
    }
    // Full-size padded packets are accepted, including the final slot.
    void packet(std::uint16_t trigger,std::uint16_t seq,int payload=1440){
        std::vector<unsigned char> p(4+payload);p[0]=static_cast<unsigned char>(seq&255);p[1]=static_cast<unsigned char>(seq>>8);
        p[2]=static_cast<unsigned char>(trigger&255);p[3]=static_cast<unsigned char>(trigger>>8);
        sockaddr_in to{};to.sin_family=AF_INET;to.sin_port=htons(8001);inet_pton(AF_INET,"127.0.0.1",&to.sin_addr);
        require(sendto(sender,reinterpret_cast<const char*>(p.data()),int(p.size()),0,reinterpret_cast<sockaddr*>(&to),sizeof(to))==int(p.size()),"data send");
    }
    void trigger(std::uint16_t t,int packets){for(int s=0;s<packets;++s)packet(t,static_cast<std::uint16_t>(s));}
};

void shutdownRetainsSourceEvidence() {
    // Production Backend sockets on loopback. One exact two-packet trigger
    // closes R. Only the first packet of R+1 is present at listener shutdown.
    for (bool bufferStartup : {false,true}) {
        FakeCard card; require(card.open(),"listener-stop card sockets");
        QTemporaryDir directory;
        AcqConfig config; config.nCards=1; config.acqTimeNs=1024;
        DataProcessor processor(0,nullptr,nullptr,config);
        FileSaver saver(0);
        paimage::Backend::Settings settings;
        settings.acquisition={1,256,32,bufferStartup ? 10000 : 0};
        settings.targets={"127.0.0.2"}; settings.localIp="127.0.0.1";
        settings.logicalTriggersPerRound=1; settings.startupFilterTriggerCount=0;
        std::atomic<bool> seen{false};
        int receipts=0;
        paimage::RawSaveTotals end;
        paimage::Backend backend(settings,{&processor},{&saver},nullptr);
        backend.receiver().observationSink=[&](const paimage::Observation& event) {
            if (bufferStartup ? event.decision==paimage::Decision::StartupBuffered :
                (event.decision==paimage::Decision::Accepted && event.trigger==11)) seen=true;
        };
        std::string why;
        require(directory.isValid() && backend.listen(why),"start listener for final raw evidence");
        require(backend.configure(1024,1000,1000),"configure raw shutdown fixture");
        require(card.readCommand()==paimage::configCommand(1024,1000,1000),"listener-stop CONFIG");
        backend.feedback(0,2);
        backend.output().startSaving(directory.path(),100,"stop",{},{},{},
            [&](const paimage::RawSaveReceipt& r) {
                if (std::string(r.event)=="listener") { end=r.totals; ++receipts; }
            });
        require(backend.startMeasurement(811),"start raw listener measurement");
        require(card.readCommand()==paimage::startCommand(),"listener-stop START");
        card.trigger(10,2);
        if (!bufferStartup) {
            require(until([&]{return saver.savedCount()==1;}),"R sealed before interrupted R+1");
            card.packet(11,0);
        }
        require(until([&]{return seen.load();}),"source accepted packet before stop");
        backend.requestStop();
        backend.stop();
        require(receipts==1 && end.truncated==1 && end.gap() && !end.covered() &&
                end.confirmed==(bufferStartup ? 0u : 1u) && !saver.pairOpen(),
                "listener shutdown dropped active/buffered evidence or certified a partial capture");
        if (!bufferStartup) for(auto side:{"A","B"})
            require(QFileInfo(directory.filePath(QString("Card1_Ch%1_stop_000.dat").arg(side))).size()==512,
                    "preceding exact raw pair changed at shutdown");
    }
    std::cout<<"PASS listener stop preserves active and startup-buffered source discards\n";
}

struct Scenario {
    FakeCard card;
    NetworkController controller;
    std::atomic<int> started{0};
    std::atomic<int> rings{0};
    std::atomic<bool> stopped{false};
    void begin(int acqTimeNs){
        require(card.open(),"fake card sockets");
        controller.setRingFeedSink([this](const TriggerGroupConstPtr&){++rings;return ImagingSubmitResult::Accepted;});
        AcqConfig config;config.nCards=1;config.acqTimeNs=acqTimeNs;config.localBindIP="127.0.0.1";
        config.targetIPs={"127.0.0.2"};config.diagnosticTraceEnabled=false;config.diagnosticLevel=0;
        QObject::connect(&controller,&NetworkController::measurementStarted,[&]{++started;});
        QObject::connect(&controller,&NetworkController::stopped,[&]{stopped=true;});
        require(controller.start(config),"production listen");
        require(!controller.sendStartMeasure(),"unconfigured START must fail");
        require(controller.sendConfigCommand(acqTimeNs,1000,1000),"configure accepted");
        require(controller.sendStartMeasure(),"start queued behind CONFIG");
        require(card.readCommand()==paimage::configCommand(acqTimeNs,1000,1000),"CONFIG wire bytes");
        card.ackConfig();
        require(until([&]{return started==1;}),"ACK starts measurement");
        require(card.readCommand()==paimage::startCommand(),"START wire bytes");
    }
    CardStats::Snapshot stats(){
        const auto all=controller.getAllCardStats();
        require(all.size()==1,"single production card stats");
        return all.front();
    }
    void settle(){QElapsedTimer timer;timer.start();while(timer.elapsed()<300){QCoreApplication::processEvents();QThread::msleep(2);}}
    void restartMeasurement(){
        require(controller.sendStopMeasure(),"production STOP");
        require(card.readCommand()==paimage::stopCommand(),"STOP wire bytes");
        require(controller.sendStartMeasure(),"second session START");
        require(until([&]{return started==2;}),"second session started");
        require(card.readCommand()==paimage::startCommand(),"second START wire bytes");
    }
    void end(){
        require(controller.sendStopMeasure(),"production STOP");
        require(card.readCommand()==paimage::stopCommand(),"STOP wire bytes");
        controller.stop();
        require(until([&]{return stopped.load();}),"asynchronous listener shutdown");
    }
};

// B-ADD-1: complete T100 then complete T104, 1 packet per trigger.
void fullGapOnly(){
    Scenario s;s.begin(512);
    s.card.trigger(100,1);
    require(until([&]{return s.stats().triggersComplete==1;}),"T100 complete");
    s.card.trigger(104,1);
    require(until([&]{return s.stats().triggersComplete==2;}),"T104 complete");
    s.settle();
    const auto v=s.stats();
    require(v.missingTriggerCount==3,"B-ADD-1 missingTriggerCount == 3");
    require(v.packetsDropped==3,"B-ADD-1 packetsDropped == 3 * expectedPackets(1)");
    require(v.triggersPartial==0,"B-ADD-1 triggersPartial == 0");
    s.end();
    std::cout<<"PASS B-ADD-1 production full gap: T100->T104 missing=3 dropped=3 partial=0\n";
}

// B-ADD-2: partial T100 (3/6 packets) then complete T104, 6 packets per trigger.
void partialPlusGap(){
    Scenario s;s.begin(4000);
    s.card.trigger(100,3);
    s.card.trigger(104,6);
    require(until([&]{const auto v=s.stats();return v.triggersComplete==1&&v.triggersPartial==1;}),"partial close plus complete");
    s.settle();
    const auto v=s.stats();
    require(v.triggersPartial==1,"B-ADD-2 triggersPartial == 1");
    require(v.missingTriggerCount==3,"B-ADD-2 missingTriggerCount == 3");
    require(v.packetsDropped==3+3*6,"B-ADD-2 packetsDropped == partial 3 + gap 3*6");
    s.end();
    std::cout<<"PASS B-ADD-2 production partial+full gap: partial=1 missing=3 dropped=21\n";
}

// B-ADD-3: adjacent triggers never count a gap.
void adjacentNoGap(){
    Scenario s;s.begin(512);
    s.card.trigger(200,1);
    s.card.trigger(201,1);
    require(until([&]{return s.stats().triggersComplete==2;}),"adjacent complete");
    s.settle();
    const auto v=s.stats();
    require(v.missingTriggerCount==0,"B-ADD-3 missingTriggerCount == 0");
    require(v.packetsDropped==0&&v.triggersPartial==0,"B-ADD-3 no loss accounted");
    s.end();
    std::cout<<"PASS B-ADD-3 production adjacent: T200->T201 missing=0 dropped=0\n";
}

// B-ADD-4: 15-bit wrap forward T32766 -> T1 == missing T32767/T0 == +2.
void wrapForward(){
    Scenario s;s.begin(512);
    s.card.trigger(32766,1);
    require(until([&]{return s.stats().triggersComplete==1;}),"T32766 complete");
    s.card.trigger(1,1);
    require(until([&]{return s.stats().triggersComplete==2;}),"T1 complete");
    s.settle();
    const auto v=s.stats();
    require(v.missingTriggerCount==2,"B-ADD-4 wrap missingTriggerCount == 2");
    require(v.packetsDropped==2,"B-ADD-4 wrap packetsDropped == 2 * expectedPackets(1)");
    s.end();
    std::cout<<"PASS B-ADD-4 production wrap forward: T32766->T1 missing=2 dropped=2\n";
}

void wrapAdjacentDropAndBackstep(){
    auto run=[](std::initializer_list<std::uint16_t> triggers, unsigned missing){
        Scenario s; s.begin(512);
        unsigned count=0;
        for(auto t:triggers){
            s.card.trigger(t,1);
            ++count;
            require(until([&]{return s.stats().triggersComplete==count;}),"wrap trigger complete");
        }
        s.settle();
        const auto v=s.stats();
        require(v.missingTriggerCount==missing && v.packetsDropped==missing &&
                v.staleTriggerPacketsDiscarded==0,"wrap gap or anchor changed");
        s.end();
        std::cout<<"PASS production";
        for(auto t:triggers) std::cout<<" "<<t;
        std::cout<<" missing="<<v.missingTriggerCount<<" dropped="<<v.packetsDropped<<" stale=0\n";
    };
    run({32767,0,1},0);
    run({32767,2},2);
    run({0,32767,3},2);
}

// B-ADD-5: recent duplicate and late backstep triggers create no gap, and the
// forward anchor never retreats (T106 must stay adjacent to T105, not T102).
void backstepNoFalseGap(){
    Scenario s;s.begin(512);
    s.card.trigger(100,1);
    require(until([&]{return s.stats().triggersComplete==1;}),"T100 complete");
    s.card.trigger(105,1);
    require(until([&]{const auto v=s.stats();return v.triggersComplete==2&&v.missingTriggerCount==4;}),"real gap counted once");
    s.card.trigger(105,1); // recent duplicate of a closed trigger
    s.card.trigger(102,1); // late backstep outside the recent window
    require(until([&]{return s.stats().triggersComplete==3;}),"late trigger assembles");
    s.card.trigger(106,1);
    require(until([&]{return s.stats().triggersComplete==4;}),"post-backstep complete");
    s.settle();
    const auto v=s.stats();
    require(v.missingTriggerCount==4,"B-ADD-5 backstep created no extra gap");
    require(v.packetsDropped==4,"B-ADD-5 dropped matches the single real gap");
    require(v.staleTriggerPacketsDiscarded==1,"B-ADD-5 recent duplicate discarded");
    s.end();
    std::cout<<"PASS B-ADD-5 production backstep/stale: missing stays 4, anchor never retreated\n";
}

// B-ADD-6: a new measurement session must not inherit the old session anchor.
void sessionResetClearsAnchor(){
    Scenario s;s.begin(512);
    s.card.trigger(100,1);
    require(until([&]{return s.stats().triggersComplete==1;}),"session 1 T100 complete");
    s.restartMeasurement();
    s.card.trigger(120,1); // would be +19 if the old anchor (100) leaked across sessions
    require(until([&]{return s.stats().triggersComplete==2;}),"session 2 T120 complete");
    s.settle();
    const auto v=s.stats();
    require(v.missingTriggerCount==0,"B-ADD-6 old anchor must not pollute the new session");
    require(v.packetsDropped==0,"B-ADD-6 no cross-session gap equivalents");
    s.end();
    std::cout<<"PASS B-ADD-6 production session reset: T100 then T120 after restart, missing=0\n";
}
// B-ADD-7: same-session large triggerSeq reset recovery. The reset transition
// itself adds no gap and no dropped equivalents; the re-established anchor
// immediately resumes normal forward gap accounting.
void sameSessionResetRecovery(){
    Scenario s;s.begin(512);
    s.card.trigger(1000,1);
    require(until([&]{return s.stats().triggersComplete==1;}),"T1000 complete");
    s.card.trigger(10,1); // backJump 990 >= 256: reset recovery, no gap
    require(until([&]{return s.stats().triggersComplete==2;}),"T10 reset trigger complete");
    s.settle();
    {
        const auto v=s.stats();
        require(v.missingTriggerCount==0,"B-ADD-7 reset transition adds no missing triggers");
        require(v.packetsDropped==0,"B-ADD-7 reset transition adds no dropped equivalents");
    }
    s.card.trigger(14,1); // forward gap from the re-established anchor
    require(until([&]{return s.stats().triggersComplete==3;}),"T14 complete");
    s.settle();
    const auto v=s.stats();
    require(v.missingTriggerCount==3,"B-ADD-7 post-reset missingTriggerCount == 3");
    require(v.packetsDropped==3,"B-ADD-7 post-reset packetsDropped == 3 * expectedPackets(1)");
    s.end();
    std::cout<<"PASS B-ADD-7 production same-session reset: T1000->T10 no gap, T10->T14 missing=3 dropped=3\n";
}

// B-ADD-8: reset back-jump threshold boundary. backJump 255 stays a small
// backstep (anchor kept, later triggers stay adjacent to it); backJump 256 is
// reset recovery (anchor re-established, later gaps count from it).
void resetThresholdBoundary(){
    {
        Scenario s;s.begin(512);
        s.card.trigger(400,1);
        require(until([&]{return s.stats().triggersComplete==1;}),"A: T400 complete");
        s.card.trigger(145,1); // direct backJump 255 < 256: small backstep
        require(until([&]{return s.stats().triggersComplete==2;}),"A: T145 backstep assembles");
        s.card.trigger(401,1); // must stay adjacent to the kept anchor T400
        require(until([&]{return s.stats().triggersComplete==3;}),"A: T401 complete");
        s.settle();
        const auto v=s.stats();
        require(v.missingTriggerCount==0,"B-ADD-8A backJump 255 must not re-anchor or count a gap");
        require(v.packetsDropped==0,"B-ADD-8A no dropped equivalents");
        s.end();
        std::cout<<"PASS B-ADD-8A production threshold 255: T400->T145 backstep, T401 adjacent, missing=0\n";
    }
    {
        Scenario s;s.begin(512);
        s.card.trigger(400,1);
        require(until([&]{return s.stats().triggersComplete==1;}),"B: T400 complete");
        s.card.trigger(144,1); // direct backJump 256 >= 256: reset recovery
        require(until([&]{return s.stats().triggersComplete==2;}),"B: T144 reset trigger complete");
        s.card.trigger(148,1); // forward gap +3 from the re-established anchor
        require(until([&]{return s.stats().triggersComplete==3;}),"B: T148 complete");
        s.settle();
        const auto v=s.stats();
        require(v.missingTriggerCount==3,"B-ADD-8B backJump 256 must re-anchor then count gap +3");
        require(v.packetsDropped==3,"B-ADD-8B packetsDropped == 3 * expectedPackets(1)");
        s.end();
        std::cout<<"PASS B-ADD-8B production threshold 256: T400->T144 reset, T144->T148 missing=3 dropped=3\n";
    }
}
}

int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    WSADATA winsock{};
    if(WSAStartup(MAKEWORD(2,2),&winsock)!=0)return 2;
    try{
        { Scenario s;s.begin(512);s.card.packet(99,0,0);s.settle();
          require(s.stats().triggersComplete==0&&s.stats().triggersPartial==1,"header-only is partial in production");
          require(s.rings==0,"header-only never reaches sync imaging");s.end(); }
        shutdownRetainsSourceEvidence();
        fullGapOnly();
        partialPlusGap();
        adjacentNoGap();
        wrapForward();
        wrapAdjacentDropAndBackstep();
        backstepNoFalseGap();
        sessionResetClearsAnchor();
        sameSessionResetRecovery();
        resetThresholdBoundary();
    }catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<'\n';WSACleanup();return 1;}
    WSACleanup();
    std::cout<<"PASS paimage production trigger-gap accounting: B-ADD-1..8\n";
    return 0;
}
