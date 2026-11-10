#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "PaimageAcquisition/OutputWorkers.h"
#include <chrono>
namespace paimage {
namespace {
void updateMax(std::atomic<std::uint64_t>& target,std::uint64_t value){auto current=target.load();while(value>current&&!target.compare_exchange_weak(current,value)){}}
}
OutputWorkers::OutputWorkers(int cards,int block,SourceCore::CardSink card,
    std::function<void(const SyncFrame&)> sync,Observer observer)
    :cardQueue_(cards,block),syncQueue_(cards,block),cardSink_(std::move(card)),
     syncSink_(std::move(sync)),observer_(std::move(observer)){}
OutputWorkers::~OutputWorkers(){stop();}
void OutputWorkers::event(Result r,Frame f){if(observer_)observer_(r,std::move(f));}
void OutputWorkers::start(){
    if(!stopping_)return;
    stopping_=false;
    try{cardWorker_=std::thread(&OutputWorkers::cardLoop,this);syncWorker_=std::thread(&OutputWorkers::syncLoop,this);}
    catch(...){stop();throw;}
}
void OutputWorkers::stop(){
    stopping_=true;cardReady_.notify_all();syncReady_.notify_all();
    if(cardWorker_.joinable())cardWorker_.join();
    if(syncWorker_.joinable())syncWorker_.join();
    {std::lock_guard<std::mutex> lock(cardMutex_);while(auto f=cardQueue_.popCard()){saveDepth_.fetch_sub(1);event(Result::ListenerDiscard,f);}}
    {std::lock_guard<std::mutex> lock(syncMutex_);while(auto f=syncQueue_.popSync())for(auto c:f->cards)event(Result::ListenerDiscard,c);}
}
void OutputWorkers::beginSession(std::uint64_t s){
    std::lock_guard<std::mutex> lock(syncMutex_);
    while(auto f=syncQueue_.popSync())for(auto c:f->cards)event(Result::SessionDiscard,c);
    syncQueue_.beginSession(s);session_=s;
    // 1430d7 clears sync queues only. Saving FIFO and in-flight card remain.
}
void OutputWorkers::setSavingEnabled(bool enabled){
    std::lock_guard<std::mutex> lock(cardMutex_);saving_=enabled;
    cardReady_.notify_all();
}
std::uint64_t OutputWorkers::configureSaving(bool enabled,std::function<void()> apply){
    std::lock_guard<std::mutex> lock(cardMutex_);
    saving_=enabled;
    if(enabled)overflowLatched_=false;
    const auto generation=++saveGeneration_;
    saveActions_.push_back({saveEnqueued_.load(),generation,std::move(apply),enabled});
    cardReady_.notify_all();
    return generation;
}
void OutputWorkers::enqueueSaveBarrier(std::function<void()> apply){
    std::lock_guard<std::mutex> lock(cardMutex_);
    if(stopping_)return;
    saveActions_.push_back({saveEnqueued_.load(),0,std::move(apply),false});
    cardReady_.notify_one();
}
void OutputWorkers::failSaving(){
    std::lock_guard<std::mutex> lock(cardMutex_);
    saving_=false;
    saveFaulted_.store(true,std::memory_order_release);
}
void OutputWorkers::pushCard(Frame f){
    std::lock_guard<std::mutex> lock(cardMutex_);
    if(!saving_){event(Result::CardDisabled,f);return;}
    if(stopping_){event(Result::ListenerDiscard,f);return;}
    if(!cardQueue_.pushCard(f)){
        saveQueueFull_.fetch_add(1);event(Result::CardFull,f);
        if(saveOverflow_&&!overflowLatched_){
            overflowLatched_=true;saving_=false;
            saveFaulted_.store(true,std::memory_order_release);
            saveActions_.push_back({saveEnqueued_.load(),0,saveOverflow_,false});
            cardReady_.notify_one();
        }
        return;
    }
    saveEnqueued_.fetch_add(1);const auto depth=saveDepth_.fetch_add(1)+1;updateMax(savePeakDepth_,depth);
    event(Result::CardQueued,f);cardReady_.notify_one();
}
void OutputWorkers::pushSync(std::uint16_t trigger,const std::vector<Frame>& frames,bool startup,
                             bool beyondCountBoundary){
    std::lock_guard<std::mutex> lock(syncMutex_);
    if(stopping_){for(auto f:frames)event(Result::ListenerDiscard,f);return;}
    auto evicted=syncQueue_.pushSync(trigger,frames,startup,beyondCountBoundary);
    for(auto& x:evicted)for(auto f:x.cards)event(Result::SyncEvicted,f);
    for(auto f:frames)event(Result::SyncQueued,f);
    syncReady_.notify_one();
}
void OutputWorkers::cardLoop(){
    // 14409d / 1440c3: 50ms condition wait. Source has no priority request here.
    while(true){Frame f;SaveAction action;bool hasAction=false;
        {std::unique_lock<std::mutex> lock(cardMutex_);
            cardReady_.wait_for(lock,std::chrono::milliseconds(50),[&]{return stopping_||!saveActions_.empty()||cardQueue_.cardDepth();});
            if(!saveActions_.empty()&&saveActions_.front().afterFrames<=saveDequeued_.load()){
                action=std::move(saveActions_.front());saveActions_.pop_front();hasAction=true;
            }else f=cardQueue_.popCard();
            if(stopping_&&!hasAction&&!f)break;}
        if(hasAction){
            if(action.start)saveFaulted_.store(false,std::memory_order_release);
            try{if(action.apply)action.apply();}
            catch(...){event(Result::CallbackFailed,{});failSaving();if(saveFailure_)saveFailure_();}
            if(action.generation)saveApplied_=action.generation;
            continue;
        }
        if(!f){try{if(saveIdle_)saveIdle_();}catch(...){event(Result::CallbackFailed,{});failSaving();}continue;}
        saveDequeued_.fetch_add(1);saveDepth_.fetch_sub(1);const auto begin=std::chrono::steady_clock::now();
        try{if(cardSink_)cardSink_(f);event(Result::CardConsumed,f);}
        catch(...){++saveFaultRejected_;event(Result::CallbackFailed,f);failSaving();if(saveFailure_)saveFailure_();}
        updateMax(maxSaveWorkerNs_,std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count());
    }
    try{if(saveExit_)saveExit_();}catch(...){event(Result::CallbackFailed,{});}
}
void OutputWorkers::syncLoop(){
    // 139c90: priority +1. No affinity request.
    syncPriorityError_=SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL)?0:int(GetLastError());
    while(!stopping_){std::optional<SyncFrame> f;
        {std::unique_lock<std::mutex> lock(syncMutex_);
            syncReady_.wait_for(lock,std::chrono::milliseconds(50),[&]{return stopping_||syncQueue_.syncDepth();});
            if(stopping_)break;
            f=syncQueue_.popSync();}
        if(!f)continue;
        if(f->session!=session_.load()){for(auto c:f->cards)event(Result::SyncStale,c);continue;}
        try{if(syncSink_)syncSink_(*f);for(auto c:f->cards)event(Result::SyncConsumed,c);}
        catch(...){for(auto c:f->cards)event(Result::CallbackFailed,c);}
    }
}
OutputWorkers::Snapshot OutputWorkers::snapshot() const noexcept{Snapshot s;s.saveEnqueued=saveEnqueued_.load();s.saveDequeued=saveDequeued_.load();s.saveQueueFull=saveQueueFull_.load();s.saveCurrentDepth=saveDepth_.load();s.savePeakDepth=savePeakDepth_.load();s.maxSaveWorkerNs=maxSaveWorkerNs_.load();s.saveFaultRejected=saveFaultRejected_.load();return s;}
}
