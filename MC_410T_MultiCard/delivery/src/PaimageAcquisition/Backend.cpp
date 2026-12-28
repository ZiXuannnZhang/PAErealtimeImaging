#include "PaimageAcquisition/Backend.h"
#include <stdexcept>
#include <algorithm>
#include <utility>
namespace paimage {
namespace {std::vector<SocketReceiver::Endpoint> endpoints(const Backend::Settings& s){
    std::vector<SocketReceiver::Endpoint> result;
    for(int c=0;c<s.acquisition.cards;++c)result.push_back({std::uint16_t(s.dataPort+c),{}});
    return result;
}}
Backend::Backend(Settings settings,std::vector<DataProcessor*> p,std::vector<FileSaver*> s,TraceWriter* trace,TimingWriter* timing,LoopLog* loopLog)
    :settings_(std::move(settings)),trace_(trace),timing_(timing),
      output_(settings_.acquisition.bits,settings_.blockSize,std::move(p),std::move(s),trace,timing,
              settings_.logicalTriggersPerRound,std::move(settings_.normalizerObserver),
              settings_.physicalRoundTimeoutSec,settings_.startupFilterTriggerCount,
              settings_.disableCountBoundary, std::move(settings_.frontendImagingGateClosedSink),
              settings_.acquisition.cards>=2 ? CrossCardGuardMode::Enabled : CrossCardGuardMode::Disabled),
     receiver_(settings_.acquisition,endpoints(settings_),{settings_.feedbackPort,{}},settings_.targets,trace,timing,loopLog,
        [this](Frame f){output_.card(f);},[this](auto t,const auto& f,bool startup){output_.sync(t,f,startup);}),
    control_(settings_.acquisition.cards,[this](const Command& cmd,const auto& cards){
        const bool stopping = cmd == stopCommand();
        const auto observe = [this, stopping](const Command& bytes,const ControlSocket::SendResult& sent){
            const bool success = sent.bytes == int(bytes.size()) && sent.error == 0;
            if(bytes[4]==3&&bytes[57]==1) receiver_.afterStartSend(sent.card,success);
            if(stopping && sent.card>=0 && std::size_t(sent.card)<stopCardSends_.size())
                stopCardSends_[sent.card] = {true,success,sent.bytes,sent.error};
            if(!trace_)return;TraceRecord r;r.monotonicNs=SocketReceiver::now();r.session=session_;r.stage=6;
            r.reason=bytes[4];r.packet=bytes[57];r.threadId=GetCurrentThreadId();
            r.card=sent.card;r.sourceIPv4=sent.targetIPv4;r.localPort=socket_.localPort();
            r.sourcePort=settings_.controlPort;r.value=sent.error;r.length=sent.bytes<0?0:sent.bytes;
            trace_->push(r);
        };
        const auto before = [this](const Command& bytes,int card){
            if(bytes[4]==3&&bytes[57]==1)receiver_.beforeStartSend(card);
        };
#ifdef MAINWINDOW_START_TEST_SEAM
        if (stopping && stopCardsBeforeFailure_ >= 0) {
            const auto prefix = (std::min)(std::exchange(stopCardsBeforeFailure_, -1), int(cards.size()));
            auto duringSend = std::exchange(duringFailedStop_, {});
            if (prefix) socket_.send(cmd, {cards.begin(), cards.begin() + prefix}, observe, before);
            if (duringSend) duringSend();
            return false;
        }
#endif
        return socket_.send(cmd,cards,observe,before);
    },SocketReceiver::now){
    if(settings_.targets.size()!=std::size_t(settings_.acquisition.cards))throw std::invalid_argument("target/card mapping");
    receiver_.rawGapSink=[this](const Observation& o){output_.observeSourceGap(o);};
    receiver_.setAssemblySink([this](int card,std::uint64_t session,std::uint64_t ingress,Time first,std::uint16_t trigger){
        output_.assemblyStarted(card,session,ingress,first,trigger);
    });
    receiver_.feedbackSink=[this](int card,int type,std::int64_t receivedNs){if(feedbackSink)feedbackSink(card,type,receivedNs);};
}
Backend::~Backend(){stop();}
bool Backend::listen(std::string& error){
    if(listening_)return true;
    if(!socket_.open(settings_.localIp,settings_.targets,settings_.controlPort,error))return false;
    try{output_.start();if(!receiver_.start(error)){output_.stop();socket_.close();return false;}}
    catch(const std::exception& e){error=e.what();stop();return false;}
    listening_=true;control_.setListening(true);return true;
}
void Backend::requestStop(){
    // Fence the producer now. Its final active/startup assembly observations
    // still belong to this capture; keep the raw audit and worker alive.
    receiver_.prepareStop();
    receiver_.requestStop();
}
void Backend::stop(){
    requestStop();
    receiver_.stop();
    if (listening_) receiver_.observeShutdown();
    output_.stop(); // only now enqueue the final capture fence and drain
    socket_.close();
    control_.setListening(false);listening_=false;
}
bool Backend::configure(int ns,int a,int b){return control_.configure(configCommand(ns,a,b),SocketReceiver::now());}
bool Backend::startMeasurement(std::uint64_t session){
    bool fenceOk=true, prepared=false;
    const bool sent=control_.start([&]{
        prepared=true;
        session_=session;
        receiver_.prepareStart(session);
        output_.beginSession(session);
    }, [&](bool ok){fenceOk=receiver_.completeStart(ok);});
    if (prepared && !(sent&&fenceOk)) output_.endSession(true, "start_failed");
    return sent&&fenceOk;
}
bool Backend::stopMeasurement(){
    stopCardSends_.assign(std::size_t(settings_.acquisition.cards), {});
    const bool sent=control_.stop([]{},[&](bool ok){
        // No input blackout while a synchronous UDP send can still fail.
        // A mixed/failed command keeps exactly the same local input session.
        if (!ok) return;
        receiver_.prepareStop();
        receiver_.completeStop(true);
    });
    // Only an all-sent local receipt closes input. Already admitted writes
    // have their own settlement. No UDP receipt confirms card stoppage.
    output_.endSession(sent);
    return sent;
}
}
