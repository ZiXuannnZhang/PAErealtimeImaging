#pragma once
#include "ControlSocket.h"
#include "ControlState.h"
#include "HostOutput.h"
#include "LoopLog.h"
#include "SocketReceiver.h"
namespace paimage {
// One immutable listening configuration. The owner marshals feedback to its
// controller thread and calls poll there. No legacy receiver or StartFence.
class Backend {
public:
    struct Settings {Config acquisition;int blockSize=50;std::string localIp;
        std::vector<std::string> targets;std::uint16_t dataPort=8001,feedbackPort=8000,controlPort=8080;
        std::uint64_t logicalTriggersPerRound=0;
        double physicalRoundTimeoutSec=0.0;
        std::uint64_t startupFilterTriggerCount=1;
        bool disableCountBoundary=false;
        PhysicalRoundNormalizer::Observer normalizerObserver;
        HostOutput::FrontendImagingGateClosedSink frontendImagingGateClosedSink;
    };
    Backend(Settings,std::vector<DataProcessor*>,std::vector<FileSaver*>,TraceWriter*,TimingWriter* = nullptr,LoopLog* = nullptr);
    ~Backend();
    bool listen(std::string&);
    void requestStop();
    void stop();
    bool configure(int durationNs,int delayA,int delayB);
    bool startMeasurement(std::uint64_t);
    bool stopMeasurement();
    struct StopCardSend { bool attempted=false, sent=false; int bytes=-1,error=0; };
    const std::vector<StopCardSend>& stopCardSends() const { return stopCardSends_; }
#ifdef MAINWINDOW_START_TEST_SEAM
    void failNextStopForTest(int cardsSent, std::function<void()> duringSend) {
        stopCardsBeforeFailure_ = cardsSent;
        duringFailedStop_ = std::move(duringSend);
    }
#endif
    void feedback(int card,int type){control_.feedback(card,type);}
    void poll(){
        const auto now = SocketReceiver::now();
        control_.poll(now);
        const auto cardWatermarks=receiver_.cardIdleWatermarks();
        output_.pollPhysicalRoundTimeout(receiver_.ingressIdleWatermark(), &cardWatermarks, SocketReceiver::now());

    }
    bool configured()const{return control_.configured();}
    bool configuring()const{return control_.configuring();}
    const std::vector<bool>& ready()const{return control_.ready();}
    const std::vector<bool>& acknowledgements()const{return control_.acknowledgements();}
    HostOutput& output(){return output_;}
    const SocketReceiver& receiver()const{return receiver_;}
    SocketReceiver& receiver(){return receiver_;}
    std::function<void(int,int,std::int64_t)> feedbackSink;
private:
    Settings settings_;TraceWriter* trace_;TimingWriter* timing_;ControlSocket socket_;
    HostOutput output_;SocketReceiver receiver_;ControlState control_;
    bool listening_=false;std::uint64_t session_=0;
    std::vector<StopCardSend> stopCardSends_;
#ifdef MAINWINDOW_START_TEST_SEAM
    int stopCardsBeforeFailure_ = -1;
    std::function<void()> duringFailedStop_;
#endif
};
}
