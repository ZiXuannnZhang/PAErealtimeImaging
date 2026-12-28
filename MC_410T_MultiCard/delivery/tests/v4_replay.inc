// V4 regression inputs from cross-review-v3 and implementation-audit-v3.
// All decisions run through the same SourceCore, HostOutput and workers as A01-A10.
static int failures;
static void expectV4(bool ok, const char* what){
    if (!ok) { ++failures; std::cerr<<"FAIL "<<what<<"\n"; }
}

#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <future>
#include <numeric>
static QString markdown(const QTemporaryDir& dir) {
    QString md;
    QDirIterator it(dir.path(),{"*.md"},QDir::Files,QDirIterator::Subdirectories);
    while(it.hasNext()){QFile f(it.next());check(f.open(QIODevice::ReadOnly),"md");md+=QString::fromUtf8(f.readAll());}
    return md;
}
static void change(bool checkPrefix=false){
    std::array<int,6> prefix{};
    Rig r(2);
    for(int mode:{0,1,2,3,4,5})for(int miss:{1,2,3,4,5,8}){
        int leaks=0,windows=0,good=0,earliest=100,locks=0;
        Time period=0;
        for(int c=0;c<4;++c)for(int rev:{0,1}){
            r.begin();r.host->onPushSync={};r.plan->ack=mode==3||mode==4;
            r.plan->plan.pulses[7].period=T/20;
            for(int i=1;i<=12;++i)r.pulse(i,i*T);
            if(mode==1)check(r.host->pollPhysicalRoundTimeout(3000000000LL),"timeout");
            if(mode==2)r.begin();
            if(mode==3)r.plan->plan.pulses[7].period=T/100;
            if(mode==4)r.plan->ack=0;
            int count=0,pulse=0;
            const Time origin=mode==1?4000000000LL:12*T;
            const Time interval=mode==5?T:T/5;
            r.host->onMembers=[=](const auto &members){
                const auto actual=(members.front()->first-origin)/interval;
                for (const auto &member:members)
                    expectV4((member->first-origin)/interval==actual,"mixed physical pulses");
            };
            r.host->onPushSync=[&](int seq){
                if(seq>=12+miss){++count;earliest=std::min(earliest,pulse);}else ++good;
            };
            for(int i=1;i<=14;++i)for(int j=0;j<4;++j){
                pulse=i;
                int a=rev?3-j:j;
                if(c==a&&i==miss)continue;
                auto t=(mode==1?4000000000LL:12*T)+i*(mode==5?T:T/5)+1000*j;
                r.feed({t,t,a,12+i-(a==c&&i>miss)});
            }
            windows+=bool(count);leaks+=count;auto s=r.host->sequenceSkewSnapshot();
            locks+=s.detected;period=s.trustedPeriodNs;r.host->endSession();r.host->onMembers={};
        }
        prefix[mode]+=good;
        expectV4(!leaks && ((mode!=3 && mode!=5)||good==8*(miss-1)), "switch mismatch/prefix");
        std::cout<<"switch "<<std::array<const char*,6>{"continuous","timeout","restart","knownPlan","planToExternal","40HzControl"}[mode]
         <<" miss="<<miss<<" badWindows="<<windows<<"/8 wrong="<<leaks<<"/"<<8*(14-miss)
         <<" firstWrongAt="<<(earliest==100?-1:earliest)<<" good="<<good<<"/"<<8*(miss-1)<<" locks="<<locks<<" period="<<period<<"\n";
    }
    if(checkPrefix)for(int i=0;i<6;++i){
        const int baseline[]={112,88,88,136,112,136};
        std::cout<<"V03 mode="<<i<<" prefix="<<prefix[i]<<"/136 min="<<baseline[i]<<"\n";
        check(prefix[i]>=baseline[i],"V03 prefix regression");
    }
}
static void switchFiles() {
    for (int mode:{0,1,2,3,4,5}) {
        QTemporaryDir dir;
        Rig r(4);
        r.plan->ack=mode==3||mode==4;
        for(int i=1;i<=12;++i) r.pulse(i,i*T);
        if(mode==1)check(r.host->pollPhysicalRoundTimeout(3000000000LL),"timeout");
        if(mode==2)r.begin();
        if(mode==3)r.plan->plan.pulses[7].period=T/100;
        if(mode==4)r.plan->ack=0;
        r.save(dir.path());
        std::vector<int> expected[4];
        for(int i=1;i<=14;++i)for(int c=0;c<4;++c) {
            if(c==0 && i==5) continue;
            auto t=(mode==1?4000000000LL:12*T)+i*(mode==5?T:T/5)+1000*c;
            r.feed({t,t,c,12+i-(c==0&&i>5),12+i});
            expected[c].push_back(12+i);
        }
        r.finish();
        check(!r.errors && !r.host->sequenceSkewSnapshot().unresolvedFrames,"switch save accounting");
        for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch)verify(dir.path(),c,ch,expected[c],4);
        std::cout<<"switch files mode="<<mode<<" physical markers=13/14/14/14 AB verified\n";
    }
}

static void tail(){
    Rig r(2);
    for(int mode=0;mode<7;mode++){
        r.plan->ack=1;r.plan->end=0;r.begin();r.host->onPushSync={};
        for(int i=1;i<=8;++i)r.pulse(i,i*T);
        if(mode==1)r.plan->end=9*T-1;
        if(mode==2)r.plan->end=9*T+2500;
        if(mode==3)r.plan->end=9*T+500;
        if(mode==4)r.plan->end=9*T+4000;
        int n=mode==6?12:9;
        for(int i=9;i<=n;++i)for(int c=0;c<4;c++){
            auto t=i*T+c*1000;
            if(mode>=5&&c==3&&i==9)std::atomic_store(&paf8::currentScan,std::shared_ptr<paf8::ScanRun>{});
            r.feed({t,t,c,i});
            std::atomic_store(&paf8::currentScan,r.plan);
        }
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        expectV4(s.directPassedGroups+s.replayedGroups==n-(mode==1)&&!s.unresolvedFrames,"tail");
        std::cout<<"tail "<<std::array<const char*,7>{"noEnd","endBeforeAll","endBeforeLast","endAfterFirst","endAfterAll","missingLastPlan","missingThenRecover"}[mode]
        <<" pub="<<s.directPassedGroups+s.replayedGroups<<"/"<<n<<" expired="<<s.droppedUnconfirmedTimeoutGroups
        <<" un="<<s.unresolvedFrames<<" period="<<s.trustedPeriodNs<<"\n";
    }
}
static void resets(){
    Rig r(2);
    for(int base:{1000,20000,32767})for(int group:{1,2,4}){
        r.begin();int gaps=0;
        for(int i=-4;i<=0;i++)r.pulse(base+i,T*(5+i));
        int next=base==32767?0:1;
        for(int i=0;i<12;i++)for(int c=0;c<4;c++){
            auto t=(6+i)*T+1000*c;int seq=c<group?next+i:maskTriggerSeq(base+1+i);
            r.feed({t,t,c,seq});
        }
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        expectV4(!s.unresolvedFrames && (base==32767 ? s.directPassedGroups+s.replayedGroups==17 : group==4 ? s.diagnosticFrames==48 && s.directPassedGroups+s.replayedGroups==5 : s.detected&&r.host->normalizerSnapshot().physicalDistinctObserved==17),"reset");
        std::cout<<"reset "<<base<<"->"<<next<<" diff="<<diffTriggerSeq(next,base)<<" cards="<<group<<" pub="<<s.directPassedGroups+s.replayedGroups
        <<" distinct="<<r.host->normalizerSnapshot().physicalDistinctObserved<<" diagnostic="<<s.diagnosticFrames<<" unresolved="<<s.unresolvedFrames<<" skew="<<s.detected<<"\n";
    }
}
static void capacity(){
    CardSequenceSkewMonitor m;m.begin(2,1);SyncAdmission q;
    auto lookup=[](Frame f){return SyncAdmission::Position{{1,0},int64_t(f->trigger+f->card)};};
    for(int i=1;i<=17;i++)q.submit({uint16_t(i),{testFrame(0,i,i,i,2*i),testFrame(1,i,i,i,2*i+1)},false,i},m,lookup,[](auto&){return SyncAdmission::PublishResult::Published;});
    auto &s=m.status;
    std::cout<<"capacity overflow="<<s.droppedUnconfirmedTimeoutGroups<<" proved="<<s.provenMismatchedGroups;
    q.poll(300000000,s,lookup,true);
    std::cout<<" totalDropped="<<s.droppedUnconfirmedTimeoutGroups<<" totalProved="<<s.provenMismatchedGroups<<" trueMismatch=17\n";
    expectV4(s.provenMismatchedGroups==17,"capacity evidence");
}
static void callbacks(){
    Rig r(2);r.host->setRingImagingTriggerLimit(4);
    std::vector<std::future<bool>> fresh;
    auto probe=[&](std::string label){
        std::promise<void> ready;auto armed=ready.get_future();
        fresh.emplace_back(std::async(std::launch::async,[&r,p=std::move(ready)]() mutable{
            p.set_value();return r.host->sequenceSkewSnapshot().measurementSession==1;
        }));
        armed.wait();
        expectV4(fresh.back().wait_for(30ms)==std::future_status::ready,"callback lock");
        std::cout<<"callback="<<label<<" concurrent_snapshot_30ms="<<(fresh.back().wait_for(30ms)==std::future_status::ready)<<"\n";
    };
    r.host->setImageEdgeSink([&](auto,bool first,bool,auto){probe(first?"first":"last");});
    r.host->setSequenceSkewSink([&](auto&){probe("skew");});
    for(int i=1;i<=10;++i)r.pulse(i,i*T,i>4);
    for(auto& f:fresh)check(f.get(),"snapshot after callback");
    r.host->setImageEdgeSink({});r.host->setSequenceSkewSink({});
}
static void across(){
    QTemporaryDir dir;Rig r(2,2,0,false);r.plan->ack=0;r.save(dir.path());
    for(int i=1;i<=6;i++)r.pulse(i,T*i);
    r.finish();
    auto s=r.host->sequenceSkewSnapshot();
    std::cout<<"round totals candidates="<<s.sourceCandidates<<" direct="<<s.directPassedGroups<<" replay="<<s.replayedGroups<<"\n";
    auto text=markdown(dir);
    expectV4(text.count("2/0/2/0/0/0/0")==4 && text.count("2/2/0/0/0/0/0")==2 &&
        !text.contains("参考卡 0") && !text.contains("偏移 未观测"),"N2 per-round ledger");
    for(auto l:text.split('\n'))if(l.contains("同步状态")||l.contains("## 最终摘要")||l.contains("## 同步结算增补"))std::cout<<l.toStdString()<<"\n";
}

#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
static QString read(const QTemporaryDir& dir,QString glob){
    QString text; QDirIterator it(dir.path(),{glob},QDir::Files,QDirIterator::Subdirectories);
    while(it.hasNext()){QFile f(it.next());check(f.open(QIODevice::ReadOnly),"read");text+=QString::fromUtf8(f.readAll());}
    return text;
}
static void scopes(int mode){
    QTemporaryDir a,b;Rig r(2,4,0,mode<4);r.save(a.path());
    int probe=0;
    if(mode==4)r.host->setSaveBoundaryFaultProbe([&]{return ++probe>=2;});
    for(int i=1;i<4;++i)r.pulse(i,i*T);
    r.pulse(4,4*T,0,mode>=4?3:-1);
    auto t=4*T+1000000;
    r.feed({t,t,0,102}); // unassignable extra outlier, independent of normal trigger 5
    uint64_t stop=0;
    if(mode==1||mode==4)stop=r.host->stopSaving();
    if(mode==2)r.host->endSession(false);
    if(mode==3){r.host->endSession();r.begin();}
    auto ticket=r.host->startSaving(b.path(),1000,"");
    bool held=stop&&!r.host->savingApplied(stop);
    if(mode>=4){ t+=1000000; r.feed({t,t,3,4}); }
    waitFor([&]{return r.host->savingApplied(ticket);});
    for(int i=5;i<=8;i++)r.pulse(i,i*T);
    r.finish();
    auto m1=read(a,"*.md"),m2=read(b,"*.md"),old=read(a,"*.jsonl"),fresh=read(b,"*.jsonl");
    auto n1=QFileInfo(a.filePath("Card1_ChA_000.dat")).size()/4,n2=QFileInfo(b.filePath("Card1_ChA_000.dat")).size()/4;
    std::cout<<"scope mode="<<mode<<" deferred="<<held<<" probe="<<probe<<" Amanifest="<<old.count('\n')<<" old102="<<old.contains("\"triggerSeq\":102")<<" Bmanifest="<<fresh.count('\n')<<" Amd="<<m1.contains("未归属 1")<<" Bmd="<<m2.contains("未归属 1")<<" final="<<m1.contains("最终摘要")<<","<<m2.contains("最终摘要")<<" card1="<<n1<<","<<n2<<" oldErrors="<<r.errors<<"\n";
    if(mode>=4){
        std::cout<<"manifest "<<old.toStdString();
        for(auto md:{m1,m2})for(auto l:md.split('\n'))if(l.contains(" listener=")||l.contains("卡 1 完整帧"))std::cout<<l.toStdString()<<"\n";
    }
    expectV4(n1==4&&n2==4&&old.contains("\"triggerSeq\":102")&&fresh.isEmpty()&&m1.contains("未归属 1")&&!m2.contains("未归属 1"),"scope");
    if(n1==4&&n2==4) {verify(a.path(),0,0,{1,2,3,4},2);verify(b.path(),0,0,{5,6,7,8},2);}
}
namespace paimage {
// Exercise a stale binding without making the production save worker
// process an invalid pointer. The held item keeps its original scope.
struct ScopeExpiryProbe {
    static auto& clock(HostOutput& h) { return h.clock_; }
    static auto& ledger(HostOutput& h) { return h.summaries_; }
    static auto& positions(HostOutput& h) { return h.positions_; }
    static auto& admission(HostOutput& h) { return h.admission_; }
    static auto& monitor(HostOutput& h) { return h.monitor_; }
    static auto& converter(HostOutput& h) { return h.converter_; }
    static void run(HostOutput& output) {
        HostOutput::Dispatch dispatch(output);
        auto& live=output.auditCards_.at(0).scope;
        check(live && output.pending_.size()==1,"pending outlier before expiry");
        auto retained=std::move(live);
        output.settleGuard(true);
        live=std::move(retained);
    }
};
}
static void expiredScope() {
    QTemporaryDir old,fresh;
    std::atomic<int> warnings{0},rejected{0};
    Rig r(4);
    auto ticket=r.host->startSaving(old.path(),1000,"",{},
        [&](const auto& result){rejected+=int(result.rejected);},{},
        [&](const auto& event){if(std::string(event.event)=="scope_expired")++warnings;});
    waitFor([&]{return r.host->savingApplied(ticket);});
    for(int i=1;i<=4;++i)r.pulse(i,i*T);
    r.feed({4*T+1000,4*T+1000,0,102});
    paimage::ScopeExpiryProbe::run(*r.host);
    r.save(fresh.path());
    for(int i=5;i<=8;++i)r.pulse(i,i*T);
    r.finish();
    std::cout<<"scope expiry receipts="<<warnings<<" rejected="<<rejected<<" newErrors="<<r.errors<<"\n";
    check(warnings==1 && rejected==1 && read(fresh,"*.jsonl").isEmpty() &&
          read(old,"*.jsonl").isEmpty() && !r.errors,"expired old scope rejection");
    for(int ch=0;ch<2;++ch){
        verify(old.path(),0,ch,{1,2,3,4},4);
        verify(fresh.path(),0,ch,{5,6,7,8},4);
    }
    std::cout<<"scope_expired=1 rejected old/new=1/0 no stale DAT or manifest\n";
}

static void delayedReceipt() {
    using namespace std::chrono_literals;
    QTemporaryDir old,fresh;
    std::promise<void> entered,release;
    auto waiting=entered.get_future();
    auto open=release.get_future().share();
    std::atomic<bool> armed{true},timedOut{false};
    Rig r(4);
    r.save(old.path());
    r.disk[0]->setOpenRaceForTest([&](auto,auto) {
        if (!armed.exchange(false)) return;
        entered.set_value();
        timedOut=open.wait_for(8s)!=std::future_status::ready;
    });
    r.pulse(1,T);
    check(waiting.wait_for(3s)==std::future_status::ready,"writer latch");
    for(int i=2;i<=4;++i) r.pulse(i,i*T);
    r.feed({4*T+1000,4*T+1000,0,102});
    const auto ticket=r.host->startSaving(fresh.path(),1000,"");
    const bool deferred=!r.host->savingApplied(ticket);
    release.set_value();
    waitFor([&]{return r.host->savingApplied(ticket);});
    for(int i=5;i<=8;++i)r.pulse(i,i*T);
    r.finish();
    const auto prior=read(old,"unresolved_manifest.jsonl");
    check(deferred && !timedOut && !r.errors && prior.count('\n')==1 &&
          prior.contains("\"triggerSeq\":102") && read(fresh,"*.jsonl").isEmpty() &&
          markdown(old).contains("未归属 1") && !markdown(fresh).contains("未归属 1"),
          "delayed writer receipt crossed requests");
    for(int ch=0;ch<2;++ch) {
        verify(old.path(),0,ch,{1,2,3,4},4);
        verify(fresh.path(),0,ch,{5,6,7,8},4);
    }
    std::cout<<"late receipt after requested rollover, old/new isolated=1/0, AB verified\n";
}

static void sameRoot() {
    QTemporaryDir dir;
    Rig r(4);
    r.save(dir.path());
    for(int i=1;i<=4;++i) r.pulse(i,i*T);
    r.feed({4*T+1000,4*T+1000,0,102});
    r.save(dir.path());
    for(int i=5;i<=8;++i) r.pulse(i,i*T);
    r.finish();
    auto manifest=read(dir,"unresolved_manifest.jsonl");
    auto obj=QJsonDocument::fromJson(manifest.toUtf8()).object();
    check(manifest.count('\n')==1 && obj["request"].toInt()==1 &&
          obj["triggerSeq"].toInt()==102 && obj["paired"].toBool() &&
          !obj["receiptId"].toString().isEmpty(),"same-root isolation key");
    QDir old(dir.filePath("_unresolved/session-1/request-1"));
    check(!QDir(dir.filePath("_unresolved/session-1/request-2")).exists() &&
          read(dir,"request.md").contains(obj["receiptId"].toString()),"receipt origin");
    for(int ch=0;ch<2;++ch) {
        verify(dir.path(),0,ch,{1,2,3,4},4);
        verify(dir.path(),0,ch,{5,6,7,8},4,1);
        verify(old,0,ch,{102},4);
        check(old.exists(obj[ch?"B":"A"].toString()),"manifest path");
    }
    std::cout<<"same-root requests=2 isolated 1/0 old/new A+B samples and receipt ID OK\n";
}

static void trial(){
    Rig r(2);
    for(int keep:{0,1,2,3,4}){
        int bad=0,windows=0,good=0;
        for(int miss:{1,2,3,4,5,8})for(int c=0;c<4;++c)for(int rev:{0,1}){
            r.plan->ack=1;r.plan->end=0;r.begin();r.host->onPushSync={};
            for(int i=1;i<=12;++i)r.pulse(i,i*T);
            r.plan->end=12*T+keep*(T/5)+10000;
            int count=0;
            r.host->onPushSync=[&](int seq){if(seq>=12+miss)++count;else ++good;};
            for(int i=1;i<=14;i++)for(int j=0;j<4;j++){
                int a=rev?3-j:j;if(a==c&&i==miss)continue;
                auto t=(12*T)+i*(T/5)+1000*j;r.feed({t,t,a,12+i-(a==c&&i>miss)});
            }
            r.host->endSession();bad+=count;windows+=bool(count);
        }
        expectV4(!bad,"sensitivity");
        std::cout<<"sensitivity old_25ms_threshold_used_for_new_pulses="<<keep<<" bad="<<bad<<"/488 windows="<<windows<<"/48 good="<<good<<"/136\n";
    }
}
static void cleanSwitch(){
    Rig r(2);r.plan->ack=0;
    for(Time target:{T/5,T})for(int mode:{0,1,2}){
        r.begin();
        auto old=target==T?T/5:T;
        for(int i=1;i<=12;++i)r.pulse(i,i*old);
        if(mode==1)r.host->pollPhysicalRoundTimeout(3000000000LL);
        if(mode==2)r.begin();
        int count=0;
        auto origin=mode==1?4000000000LL:12*old;
        r.host->onPushSync=[&](int seq){
            auto wait=r.now-(origin+(seq-12)*target);
            std::cout<<"clean target="<<target<<" mode="<<mode<<" seq="<<seq<<" wait="<<wait<<"\n";
            expectV4(seq==13+count++ && wait>=0 && wait<=4*target,"clean order/budget");
        };
        for(int i=1;i<=14;++i)r.pulse(12+i,origin+i*target);
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        expectV4(count==14&&!s.detected&&s.trustedPeriodNs==target&&!s.unresolvedFrames,"clean switch");
        r.host->onPushSync={};
    }
}
static void back(){
    Rig r(2);r.plan->ack=0;
    for(int mode:{0,1,2}){
        r.begin();for(int i=1;i<=12;++i)r.pulse(i,i*T/5);
        if(mode==1)r.host->pollPhysicalRoundTimeout(3000000000LL);
        if(mode==2)r.begin();
        int passed=0;r.host->onPushSync=[&](int){++passed;};
        for(int i=1;i<=14;++i)r.pulse(12+i,(mode==1?4000000000LL:12*T/5)+i*T);
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        expectV4(passed==14&&s.trustedPeriodNs==T,"200to40");
        std::cout<<"200to40 mode="<<mode<<" pass="<<passed<<"/14 period="<<s.trustedPeriodNs<<" expired="<<s.droppedUnconfirmedTimeoutGroups<<"\n";
        r.host->onPushSync={};
    }
}

#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"
#include <QDirIterator>
#include <QTextStream>
static void replayAuto(const Trace& data,bool bad){
    QTemporaryDir root;
    AutoSaveRoundCoordinator co;co.configure(root.path(),0);
    auto start=co.beginSession(0); Rig r(7500); r.host->stop();r.host.reset();
    std::vector<DataProcessor*> procs; std::vector<FileSaver*> sav;
    for(int c=0;c<4;c++){procs.push_back(r.cpus[c].get());sav.push_back(r.disk[c].get());}
    int commits=0;
    r.host=std::make_unique<HostOutput>(32,100,procs,sav,nullptr,nullptr,2400,[&](auto&e){
        if(e.kind==PhysicalRoundEvent::Kind::TimeoutBoundary){
            auto a=co.commitBoundary(e.measurementSession,e.roundGeneration,AutoSaveBoundaryKind::Timeout,"independent");
            check(a.committed,"directory");++commits;
        }
    },2.,0,true,HostOutput::FrontendImagingGateClosedSink{},CrossCardGuardMode::Enabled,[&]{return r.now;});
    r.host->setSequenceSkewSink([&](auto&){++r.alerts;});
    r.host->setMeasurementSessionBinder([&](uint64_t s){return co.bindMeasurementSession(s).newSessionGen;});
    r.host->setSaveSessionResolver([&](uint64_t s,uint64_t g){return co.resolveRound(s,g).sessionGen;});
    r.host->start();r.begin();
    scan::Request req;req.resolve=co.scanResolver();req.automatic=co.requestId();req.request=1;
    auto ticket=r.host->startSaving(start.directory,1000,"",co.directoryResolver(),[&](auto&v){
        if(v.discarded||v.ioFault||v.failed||v.rejected)++r.errors;
    },{},{},{},req);
    waitFor([&]{return r.host->savingApplied(ticket);});
    auto snap=[&]{
        auto s=r.host->tryCardRoundDisplaySnapshot();
        if(!s) waitFor([&]{s=r.host->tryCardRoundDisplaySnapshot();return bool(s);});
        check(s->visible==2400 && s->sequenceSkewDetected==bad,"snapshot");
        for(int c=0;c<4;++c) check(s->complete[c]==2400,"complete card");
        std::cout<<"UI gen="<<s->round.roundGeneration<<" visible="<<s->visible<<" complete=";
        for(int c=0;c<4;++c)std::cout<<s->complete[c]<<",";
        std::cout<<" skew="<<s->sequenceSkewDetected<<"\n";
    };
    int published=0;
    r.host->onMembers=[&](auto &frames){
        ++published;
        for(auto &f:frames) check(!bad && f->trigger==published,"field physical member");
    };
    r.trace=&data;
    Time next=data.cards.front().now+5000000;int i=0;
    for(auto e:data.cards){
        while(next<e.now){r.now=next;r.host->pollPhysicalRoundTimeout(next);next+=20000000;}
        if(r.host->cardDepth(e.card)>96)waitFor([&]{return r.host->cardDepth(e.card)<48;});
        if(!bad&&r.candidates-r.delivered>90)waitFor([&]{return r.candidates-r.delivered<40;});
        r.feed(e);
        if (++i%9600==0) snap();
        if(i%64==0 && r.host->sequenceSkewSnapshot().unresolvedFrames) {
            std::cout<<"first unresolved by input "<<i<<" seq="<<e.seq<<" card="<<e.card<<"\n";
            throw std::runtime_error("unexpected raw isolation");
        }
    }
    r.finish();
    auto s=r.host->sequenceSkewSnapshot();
    std::cout<<"auto "<<(bad?"008-010":"012-014")<<" commits="<<commits<<" errors="<<r.errors<<" alerts="<<r.alerts<<" pass="<<s.directPassedGroups+s.replayedGroups<<" blocked="<<s.blockedConfirmedSkewGroups<<" un="<<s.unresolvedFrames<<" maxReady="<<s.maxReplayDelayNs<<" evicted="<<s.syncEvictedFrames<<"\n";
    check((!bad || s.blockedConfirmedSkewGroups==7197) && commits==2 && !r.errors && !s.unresolvedFrames && !s.syncEvictedFrames && r.alerts==int(bad) &&
          published==(bad?0:7200) && s.sourceCandidates==(bad?7197:7200) && s.maxReplayDelayNs<=4*T,"field ledger");
    for(int j=0;j<3;j++){
        auto dir=co.resolveRound(r.session,j).directory;
        for(int c=0;c<4;c++){
            std::vector<int> seq;
            for(int k=0;k<2400;++k)seq.push_back((bad?12832+(c>=2):1)+j*2400+k);
            for(int ch=0;ch<2;ch++)verify(dir,c,ch,seq,7500);
        }
        check(!QDir(dir+"/_late").exists()&&!QDir(dir+"/_unresolved").exists(),"routing");
        std::cout<<QFileInfo(dir).fileName().toStdString()<<" A/B OK\n";
        QDirIterator it(dir,{"*.md"},QDir::Files);
        check(it.hasNext(),"missing final report");
        while(it.hasNext()){
            QFile f(it.next());check(f.open(QIODevice::ReadOnly),"report");auto md=QString::fromUtf8(f.readAll());
            check(!bad || md.mid(md.lastIndexOf("同步状态")).startsWith("同步状态 3，"),"skew round status");
            check(md.contains("最终摘要") && md.contains("正式 A/B 2400") && !md.contains("参考卡 0"),"field summary");
            std::cout<<md.mid(md.lastIndexOf("同步状态")).section('\n',0,4).toStdString()<<"\n";
        }
    }
}

#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
static void report(QDir d, bool detail) {
    QDirIterator it(d.path(),QDir::Files,QDirIterator::Subdirectories);
    int un=0,late=0,rows=0,broken=0;
    while(it.hasNext()){
        auto path=it.next();
        if(path.endsWith(".dat")){
            if(path.contains("/_unresolved/")) ++un;
            else if(path.contains("/_late/")) ++late;
            else if(path.contains("_ChA")) std::cout<<" "<<it.fileName().toStdString()<<"="<<it.fileInfo().size()/4;
        }else if(path.endsWith(".jsonl")){
            QFile f(path); f.open(QIODevice::ReadOnly);
            while(!f.atEnd()){
                auto v=QJsonDocument::fromJson(f.readLine()).object(); ++rows;
                for(auto ch:{"A","B"}) if(!it.fileInfo().dir().exists(v[ch].toString())) ++broken;
            }
        }else if(detail && path.endsWith(".md")){
            QFile f(path); f.open(QIODevice::ReadOnly);
            auto text=QString::fromUtf8(f.readAll());
            for(auto l:text.split('\n')) if(l.contains("同步状态")||l.contains("共同位置缺口")||l.contains("卡 1 完整")||l.contains("卡 4 偏移")||l.contains("边界 ")) std::cout<<"\n"<<l.toStdString();
        }
    }
    std::cout<<"\nunresolvedPairs="<<un/2<<" latePairs="<<late/2<<" manifests="<<rows<<" missingRefs="<<broken<<"\n";
}
static void show(Rig&r){
    auto s=r.host->sequenceSkewSnapshot();
    std::cout<<"cand="<<s.sourceCandidates<<" pass="<<s.directPassedGroups+s.replayedGroups<<" skew="<<s.detected<<" expired="<<s.droppedUnconfirmedTimeoutGroups<<" un="<<s.unresolvedFrames<<" period="<<s.trustedPeriodNs<<" evicted="<<s.syncEvictedFrames<<" n="<<r.host->normalizerSnapshot().physicalDistinctObserved<<" err="<<r.errors<<"\n";
}

#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"
#include <QDirIterator>
#include <algorithm>
static QString readMD(QString path){
    QString out; QDirIterator it(path,{"*.md"},QDir::Files,QDirIterator::Subdirectories);
    while(it.hasNext()){QFile f(it.next());check(f.open(QIODevice::ReadOnly),"md");out+=QString::fromUtf8(f.readAll());}
    return out;
}
static void freq(){
    Rig r(2);
    for(bool plan:{false,true})for(bool restart:{false,true})for(int hz:{40,200}) {
        int bad=0,windows=0,good=0,locks=0; Time measured=0;
        for(int c=0;c<4;++c) for(int reverse:{0,1}){
            r.begin();r.plan->ack=plan;r.plan->plan.pulses[7].period=T/20;
            r.host->onPushSync=nullptr;
            for(int i=1;i<=12;++i)r.pulse(i,i*T);
            if(restart)r.begin();
            else check(r.host->pollPhysicalRoundTimeout(3000000000LL),"timeout");
            r.plan->plan.pulses[7].period=50000000/hz;
            int leaked=0;
            r.host->onPushSync=[&](int seq){if(seq>=105)++leaked;else ++good;};
            for(int i=1;i<=12;++i)for(int j=0;j<4;++j){
                int a=reverse?3-j:j;
                if(c==a&&i==5)continue;
                auto t=4000000000LL+i*(1000000000/hz)+1000*j;
                r.feed({t,t,a,100+i-(a==c&&i>5)});
            }
            windows+=bool(leaked);bad+=leaked;auto s=r.host->sequenceSkewSnapshot();
            locks+=s.detected;measured=s.trustedPeriodNs;
            r.host->endSession();
        }
        std::cout<<"freq source="<<(plan?"control":"external")<<" boundary="<<(restart?"new_session":"timeout")<<" Hz=40->"<<hz<<" leaked_windows="<<windows<<"/8 mismatch="<<bad<<"/56 normal="<<good<<"/32 locked="<<locks<<"/8 period="<<measured<<"\n";
    }
}
static void autodata(int miss,int pause,bool edge,bool stop=false){
    QTemporaryDir root; AutoSaveRoundCoordinator co; co.configure(root.path(),0);
    auto start=co.beginSession(0); Rig r(2,2100,0,false);
    r.host->stop(); r.host.reset();
    std::vector<DataProcessor*> processors;std::vector<FileSaver*> savers;
    for(int i=0;i<4;i++){processors.push_back(r.cpus[i].get());savers.push_back(r.disk[i].get());}
    int commits=0;
    r.host=std::make_unique<HostOutput>(32,100,processors,savers,nullptr,nullptr,2100,[&](const PhysicalRoundEvent&e){
        if(e.kind==PhysicalRoundEvent::Kind::CountBoundary){
            auto a=co.commitBoundary(e.measurementSession,e.roundGeneration,AutoSaveBoundaryKind::Count,"review");
            check(a.committed,"commit");++commits;
        }
    },2.,0,false,HostOutput::FrontendImagingGateClosedSink{},CrossCardGuardMode::Enabled,[&]{return r.now;});
    r.host->setMeasurementSessionBinder([&](uint64_t session){return co.bindMeasurementSession(session).newSessionGen;});
    r.host->setSaveSessionResolver([&](uint64_t session,uint64_t gen){return co.resolveRound(session,gen).sessionGen;});
    r.host->start();r.begin();
    scan::Request req;req.resolve=co.scanResolver();req.request=1;req.automatic=co.requestId();
    auto ticket=r.host->startSaving(start.directory,1000,"",co.directoryResolver(),[&](auto&v){
        if(v.rejected||v.discarded||v.ioFault||v.failed)++r.errors;
    },{}, {},{},req);
    waitFor([&]{return r.host->savingApplied(ticket);});
    std::vector<int> wanted[4][2];
    for(int i=1;i<=(stop?2100:4200);i++){
        auto first=i*T+(i>2100?Time(pause-25)*1000000:0);
        if(i==2101&&pause>25)r.host->pollPhysicalRoundTimeout(first-1000000);
        if(r.host->cardDepth(1)>120)waitFor([&]{return r.host->cardDepth(1)<48;});
        for(int c=0;c<4;++c){
            if(!c&&i==miss)continue;
            auto t=first+30000*c;
            int wire=maskTriggerSeq(32740+i+(c>=2)-(!c&&edge&&i>miss));
            wanted[c][(i-1)/2100].push_back(i);r.feed({t,t,c,wire,i});
        }
    }
    r.finish();
    for(int round=0;round<(stop?1:2);++round){
        auto dir=co.resolveRound(r.session,round).directory;
        for(int card=0;card<4;card++)for(int ch=0;ch<2;ch++)verify(dir,card,ch,wanted[card][round],2);
        check(!QDir(dir+"/_late").exists()&&!QDir(dir+"/_unresolved").exists(),"unexpected paths");
    }
    auto md=readMD(start.directory);
    auto gap=QString("卡 1 共同位置缺口 %1..%1").arg(miss-1);
    auto last=md.lastIndexOf("同步状态");
    auto final=md.mid(last);
    std::cout<<"auto N2100 "<<(edge?"edge":"wire")<<" miss="<<miss<<" pause="<<pause<<" stop="<<stop<<" commits="<<commits<<" samples=OK errors="<<r.errors<<" gap="<<final.contains(gap)<<" incomplete="<<final.contains("本圈未完整 1")<<" card4end="<<final.contains("卡 4 偏移 1 首末号 32742/2073")<<" md="<<md.size()<<"\n";
    expectV4(final.contains(gap)&&!r.errors&&commits==(stop?1:2),"auto gap");
    if(stop||!final.contains(gap))std::cout<<final.left(420).toStdString()<<"\n";
}
static void groupGap(){
    for(int group:{2,4})for(bool edge:{false,true}){
        Rig r(2);
        for(int i=1;i<=25;++i)for(int c=0;c<4;++c){
            if(i==6&&c<group)continue;
            auto t=i*T+c*1000;
            r.feed({t,t,c,i-(edge&&c<group&&i>6)});
        }
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        if(group==2||!edge)expectV4(!s.unresolvedFrames&&r.host->normalizerSnapshot().physicalDistinctObserved==24+(group==2),"gap");
        std::cout<<"skip true pulse 6 group="<<group<<" wire="<<(edge?"counter_did_not_advance":"jump")<<" candidates="<<s.sourceCandidates<<" pass="<<s.directPassedGroups+s.replayedGroups<<" un="<<s.unresolvedFrames<<" visible_total="<<r.host->normalizerSnapshot().physicalDistinctObserved<<" skew="<<s.detected<<"\n";
    }
}
static void jitter(){
Rig r(2);
    for(int late:{1,2,5,10})for(int us:{12000,12500,12600,16000,23000}){
        r.begin();
        for(int i=1;i<=15;++i)for(int c=0;c<4;++c){
            auto t=i*T+(c==3&&i==late?1000LL*us:0);
            r.feed({t,t,c,i});
        }
        r.host->endSession();
        auto s=r.host->sequenceSkewSnapshot();
        expectV4(s.directPassedGroups+s.replayedGroups==15&&!s.detected&&!s.unresolvedFrames,"jitter");
        std::cout<<"jitter_pulse="<<late<<" us="<<us<<" pass="<<s.directPassedGroups+s.replayedGroups<<" un="<<s.unresolvedFrames<<" expired="<<s.droppedUnconfirmedTimeoutGroups<<" skew="<<s.detected<<"\n";
    }
    }
static void probes(){
    {
        // The four-group bootstrap batch is published under the source
        // lock. Drain that batch, then deliver the adjacent healthy round
        // one at a time in the same request, on the same capacity-one queue.
        QTemporaryDir dir; Rig r(2,4,0,false,4,1);
        r.plan->ack=0; r.save(dir.path());
        for(int i=1;i<=8;++i) {
            r.pulse(i,i*T);
            if(i>=4) waitFor([&] {
                const auto s=r.host->sequenceSkewSnapshot();
                return r.delivered.load()+int(s.syncEvictedFrames/4)==i;
            });
        }
        r.finish();
        const auto lost=r.host->sequenceSkewSnapshot().syncEvictedFrames;
        const auto md=markdown(dir);
        check(lost && md.count("## 最终摘要")==2 &&
              md.contains("同步输出淘汰位置") && md.contains("成像输入 未完整") &&
              md.contains("同步入队/消费/淘汰/未交付 4/4/0/0") &&
              md.contains("成像输入 已核对"),"eviction must not contaminate the next round");
        std::cout<<"same request pressured round lost frames="<<lost
                 <<" healthy successor queued/consumed/evicted/discarded=4/4/0/0 AB intact\n";
        for(int c=0;c<4;++c) for(int ch=0;ch<2;++ch) {
            verify(dir.path(),c,ch,{1,2,3,4},2);
            verify(dir.path(),c,ch,{5,6,7,8},2,1);
        }
    }
    for(int omit:{0,1,2,3}) {
        QTemporaryDir dir; Rig r(2,10,0,false); r.save(dir.path());
        std::cout<<"\nSTOP N10 tail omit="<<omit+1<<"\n";
        for(int i=1;i<=10;++i) r.pulse(i,i*T,0,i==10?omit:-1);
        r.finish(); show(r); report(dir.path(),omit==0);
    }
    for(int affected:{1,2}) for(int miss:{5,10}){
        QTemporaryDir dir; Rig r(2,10,0,false); r.save(dir.path());
        std::cout<<"\nN10x2 HW miss="<<miss<<" affected="<<affected<<"\n";
        for(int i=1;i<=20;++i) for(int c=0;c<4;++c){
            if(i==miss&&c<affected)continue;
            auto t=T*i+1000*c;
            r.feed({t,t,c,i-(i>miss&&c<affected)});
        }
        r.finish(); show(r); report(dir.path(),affected==1&&miss==10);
    }
    for(int mode:{0,1,2,3}){
        QTemporaryDir dir; Rig r(2); r.save(dir.path());
        std::cout<<"\nmode="<<mode<<" (0=normal,1=all-reset,2=all-gap,3=single-reset)\n";
        for(int i=1;i<=20;++i) for(int c=0;c<4;++c){
            int seq=1000+i;
            if(i>5){if(mode==1||(mode==3&&!c))seq=i-5; if(mode==2)++seq;}
            r.feed({i*T,i*T,c,seq});
        }
        r.finish(); show(r); report(dir.path(),false);
    }
    for(int k:{0,1}){
        QTemporaryDir dir; Rig r(2,10,k,true); r.save(dir.path());
        std::cout<<"\nfirst jitter K="<<k<<"\n";
        for(int i=1;i<=12;++i)for(int c=0;c<4;++c){
            Time t=i*T+(i==1&&c==3?16000000:0);r.feed({t,t,c,i});
        }
        r.finish(); show(r); report(dir.path(),false);
    }
    {
        QTemporaryDir dir; Rig r(2,10,0,true,4,1); r.plan->ack=0; r.save(dir.path());
        std::cout<<"\nqueue pressure\n";
        for(int i=1;i<=4;++i)r.pulse(i,i*T);
        r.finish();show(r);report(dir.path(),true);
        const auto status=r.host->sequenceSkewSnapshot();
        const auto final=markdown(dir).section("## 最终摘要",-1);
        for(auto line:final.split('\n')) if(line.contains("同步入队")||line.contains("同步输出淘汰位置"))
            std::cout<<line.toStdString()<<"\n";
        check(status.syncEvictedFrames && final.count("同步输出淘汰位置")*4==int(status.syncEvictedFrames) &&
              final.contains("成像输入 未完整"),"real worker eviction accounting");
    }
    {
        QTemporaryDir dir; Rig r(2,10,0,true);r.plan->ack=0;r.save(dir.path());
        for(int i=1;i<=12;++i)r.pulse(i,i*T);
        std::cout<<"\nexternal 40 then idle then 200, card1 skips pulse 5\n";
        r.host->pollPhysicalRoundTimeout(3000000000LL);
        r.host->onPushSync=[](int seq){std::cout<<" pub="<<seq;};
        for(int i=1;i<=12;++i)for(int c=0;c<4;++c){
            if(!c&&i==5)continue;
            auto t=4000000000LL+i*T/5+1000*c;r.feed({t,t,c,100+i-(!c&&i>5)});
        }
        r.finish();show(r);report(dir.path(),false);
    }
    Trace normal,skew;
    if(loadTrace(normal,skew)){
        for(int phase:{0,5,10,15}){
            Rig r(2);
            Time next=normal.cards.front().now+phase*1000000;
            int wrong=0;
            r.trace=&normal;
            r.host->onPushSync=[&](int seq){expectV4(seq==++wrong,"poll order");};
            for(auto e:normal.cards){
                while(next<e.now){r.now=next;r.host->pollPhysicalRoundTimeout(next);next+=20000000;}
                r.feed(e);
            }
            r.host->endSession();
            expectV4(wrong==7200,"phase");
            std::cout<<"real normal 20ms poll phase="<<phase<<" ";show(r);
        }
    }
    }
static void autoCases(){
    freq();groupGap();
    for(bool edge:{false,true}) for(int miss:{1,1500,2100})for(int pause:{25,300})autodata(miss,pause,edge);
    autodata(2100,25,false,true);
    }


static void limitCases() {
    auto pos=[](Frame f){return SyncAdmission::Position{{1,0},f->trigger};};
    check(SyncAdmission::admissionBudgetNs(-1)==250000000,"negative period");
    for(Time period=1000000;period<=200000000;period+=1000000)
        check(SyncAdmission::admissionBudgetNs(period)>=SyncAdmission::admissionBudgetNs(period-1),"monotonic");
    for (int offset:{-1,0,1}) {
        const std::pair<Time,Time> budgets[] = {{0,250000000},{100000000,400000000},
            {50000000,200000000},{25000000,200000000},{12500000,100000000},{5000000,40000000}};
        for(auto [t,budget]:budgets) {
            check(SyncAdmission::admissionBudgetNs(t)==budget,"admission budget");
            CardSequenceSkewMonitor m;m.begin(2,1);m.status.trustedPeriodNs=t;
            SyncAdmission q;
            q.submit({1,{testFrame(0,1,T,T,1),testFrame(1,1,T,T,2)},false,T},m,pos,[](auto&){return SyncAdmission::PublishResult::Published;});
            q.poll(T+budget+offset,m.status,pos);
            check(q.pending()==(offset<=0),"deadline inclusivity");
        }
        CardSequenceSkewMonitor m;m.begin(2,1);m.status.trustedPeriodNs=T;
        m.status.state=SyncAdmissionState::Synced;
        SyncAdmission q;
        q.submit({1,{testFrame(0,1,T,T,1),testFrame(1,1,T+T/2+offset,2*T,2)},false,2*T},
                 m,pos,[](auto&){return SyncAdmission::PublishResult::Published;});
        check(m.status.directPassedGroups==unsigned(offset<0),"strict half period");
        QTemporaryDir dir;Rig r(2);r.save(dir.path());r.pulse(1,T);
        const auto cutoff=T+2000000000LL;
        r.host->assemblyStarted(0,1,900,T*2,2);
        check(r.host->pollPhysicalRoundTimeout(cutoff),"old ingress");
        r.host->card(testFrame(0,2,2*T,cutoff+100000000+offset,900));
        r.finish();
        check(QDir(dir.filePath("_late")).exists()==(offset>0),"tail deadline");
        std::cout<<"T/2,6 budgets,tail 100ms offset_ns="<<offset<<" OK\n";
    }
    for(int mode=0;mode<6;++mode) {
        Rig r(2);
        if (mode==5) r.plan->sent=-10*T;
        for(int i=1;i<=8;++i)r.pulse(i,i*T);
        auto p=r.plan;
        p->valid=true;p->result.counts[7]=mode==2?10:9;
        p->invalid[7]=mode==1;
        p->end=9*T-1;
        if(mode==3) p->ack=0;
        if(mode==4) p->plan.pulses[7].delay=100000000;
        r.pulse(9,9*T);
        r.host->endSession();
        auto s=r.host->sequenceSkewSnapshot();
        std::cout<<"terminal mode="<<mode<<" pass="<<s.directPassedGroups+s.replayedGroups<<"\n";
        expectV4(s.directPassedGroups+s.replayedGroups==8+(mode==0),"terminal proof");
    }
}

static void positionCases() {
    // A third independent witness just after 2T must be independent of
    // polling order. Beyond the raw-only budget, even a perfect match is late.
    for(int scenario:{0,1,2,3}) {
        CommonRoundTracker tracker(4);
        int confirmed=0,expired=0,vacant=0;
        auto keep=[&](const CommonRoundTracker::Result& x) {
            if(x.vacant) ++vacant;
            else if(x.position<0) ++expired;
            else if(x.frame->card<2 && x.frame->first>=6*T) ++confirmed;
        };
        for(int i=1;i<=8;++i) for(int card:{2,3,0,1}) {
            if(i==5 && card<2)continue;
            auto first=i*T;
            if(i==8 && card==3 && scenario==3) first+=T/2;
            auto at=i==8?(scenario==2?9*T+1:scenario==3?8*T+T/2:8*T+1000):i*T;
            if(i==8 && card==2 && scenario==0) tracker.flush(at,T,false,keep);
            tracker.add(testFrame(card,i-(i>5&&card<2),first,at,4*i+card),T,at,keep);
            if(i==8 && card==1 && scenario==1) tracker.flush(at,T,false,keep);
        }
        tracker.flush(10*T,T,true,keep);
        std::cout<<"third witness scenario="<<scenario<<" confirmed="<<confirmed<<" isolated="<<expired<<"\n";
        check(!vacant && (scenario<2?(confirmed==6&&!expired):(!confirmed&&expired>=2)),"paired raw deadline");
    }
    for(int mode:{0,1,2}) {
        CommonRoundTracker tracker(4);
        int vacant=0;
        auto keep=[&](const CommonRoundTracker::Result& x){vacant+=x.vacant;};
        for(int i=1;i<=(mode==2?5:6);++i) for(int c=0;c<4;++c) {
            const auto t=(i+(mode==0&&i==6))*T;
            tracker.add(testFrame(c,i+(mode==1&&i==6),t,t,4*i+c),T,t,keep);
        }
        tracker.flush(10*T,T,true,keep);
        check(!vacant,"time alone, sequence alone, or stop cannot imply vacancy");
    }
    std::cout<<"no inferred vacancy: 2T only, +2 only, no successor OK\n";
    for(int mask:{3,12,15}) for(int miss:{5,10,11}) for(int hardware:{0,1}) {
        if(mask==15 && hardware) continue;
        QTemporaryDir root;
        AutoSaveRoundCoordinator co; co.configure(root.path(),0);
        auto start=co.beginSession(0);
        Rig r(4,10,0,false);
        r.host->stop();r.host.reset();
        std::vector<DataProcessor*> cpus;
        std::vector<FileSaver*> disks;
        for(int c=0;c<4;++c){cpus.push_back(r.cpus[c].get());disks.push_back(r.disk[c].get());}
        int boundaries=0;
        r.host=std::make_unique<HostOutput>(32,100,cpus,disks,nullptr,nullptr,10,[&](const auto&e){
            if(e.kind==PhysicalRoundEvent::Kind::CountBoundary){
                auto b=co.commitBoundary(e.measurementSession,e.roundGeneration,AutoSaveBoundaryKind::Count,"matrix");
                check(b.committed,"directory");++boundaries;
            }
        },2.,0,false,HostOutput::FrontendImagingGateClosedSink{},CrossCardGuardMode::Enabled,[&]{return r.now;});
        r.host->setMeasurementSessionBinder([&](auto s){return co.bindMeasurementSession(s).newSessionGen;});
        r.host->setSaveSessionResolver([&](auto s,auto g){return co.resolveRound(s,g).sessionGen;});
        r.host->start();r.begin();
        scan::Request req;req.resolve=co.scanResolver();req.request=1;req.automatic=co.requestId();
        const auto id=r.host->startSaving(start.directory,1000,"",co.directoryResolver(),{},{},{},{},req);
        waitFor([&]{return r.host->savingApplied(id);});
        std::vector<int> truth[2][4];
        for(int i=1;i<=20;++i) {
            if (i==miss+3 && hardware) r.host->pollPhysicalRoundTimeout(i*T-1);
            for(int c=0;c<4;++c) {
                bool affected=mask&(1<<c);
                if(affected && i==miss)continue;
                const auto t=i*T+c*1000;
                r.feed({t,t,c,maskTriggerSeq(32762+i-(hardware&&affected&&i>miss)),i});
                truth[(i-1)/10][c].push_back(i);
            }
            if (i==miss+3 && hardware) r.host->pollPhysicalRoundTimeout(i*T+4000);
        }
        r.finish();
        auto s=r.host->sequenceSkewSnapshot();
        std::cout<<"mask="<<mask<<" miss="<<miss<<" hardware="<<hardware<<" boundaries="<<boundaries
                 <<" un="<<s.unresolvedFrames<<" locked="<<s.detected<<"\n";
        check(boundaries==2 && !s.unresolvedFrames && s.detected==bool(hardware),"position ledger");
        for(int j=0;j<2;++j) {
            auto dir=co.resolveRound(r.session,j).directory;
            auto md=readMD(dir);
            auto final=md.mid(md.lastIndexOf("## 最终摘要"));
            for(int c=0;c<4;++c) {
                for(int ch=0;ch<2;++ch)verify(dir,c,ch,truth[j][c],4);
                if(truth[j][c].size()==9)
                    expectV4(final.contains(QString("卡 %1 共同位置缺口 %2..%2").arg(c+1).arg((miss-1)%10)),"position missing interval");
            }
        }
    }
    for(int k:{0,1,2}){
        QTemporaryDir d;Rig r(4,10,0,false);r.save(d.path());
        for(int i=1;i<=20+k;++i) {
            if(i==3)check(!r.host->stageRoundPolicy({10,uint64_t(k),false,2.,55}),"stage K");
            if(i==11)continue;
            r.pulse(i,i*T);
            if(i==12){
                auto n=r.host->normalizerSnapshot();
                check(n.span==2&&n.currentPhysicalDistinctCount==1&&n.policy.revision==55,"empty head");
            }
        }
        r.finish();
        for(int c=0;c<4;++c) for(int ch=0;ch<2;++ch){
            std::vector<int> expected;
            for(int i=std::max(12,11+k);i<=20+k;++i) expected.push_back(i);
            verify(d.path(),c,ch,expected,4,1);
        }
        std::cout<<"empty position zero K="<<k<<" actual=1 span=2 DAT OK\n";
    }
    for(int n:{2,3}) {
        Rig r(2);
        for(int i=1;i<=5+n;++i) for(int c=0;c<4;++c) {
            if(i==5&&c<2) continue;
            auto t=i*T+c*1000;
            r.feed({t,t,c,i-(i>5&&c<2)});
        }
        r.host->endSession();
        check(r.host->sequenceSkewSnapshot().unresolvedFrames==(n==2?4:0),"two observations insufficient");
    }
}

static void segmentCases() {
    {
        Rig locked(2);
        for(int i=1;i<=5;++i)locked.pulse(1000+i,i*T,1);
        check(locked.host->sequenceSkewSnapshot().detected,"prior skew");
        for(int i=1;i<=12;++i)locked.pulse(i,(i+5)*T);
        check(locked.host->sequenceSkewSnapshot().originUnknown,"common break while locked");
        locked.plan->end=18*T;
        locked.plan=std::make_shared<paf8::ScanRun>();
        locked.plan->plan.config.resize(2);locked.plan->operation=22;
        locked.plan->sent=19*T;locked.plan->ack=19*T+10;
        locked.plan->plan.hasDaq=true;locked.plan->plan.pulses[7].period=T/20;
        std::atomic_store(&paf8::currentScan,locked.plan);
        for(int i=1;i<=5;++i)locked.pulse(12+i,(18+i)*T+1000);
        locked.host->endSession();
        auto s=locked.host->sequenceSkewSnapshot();
        check(s.detected && !s.originUnknown && !s.directPassedGroups && !s.replayedGroups,
              "verified origin cannot unlock an existing skew");
        std::cout<<"new origin verified, existing skew lock retained\n";
    }
    {
        QTemporaryDir dir; Rig wrap(4); wrap.save(dir.path());
        for(int i=1;i<=5;++i)wrap.pulse(32761+i,i*T);
        wrap.pulse(0,7*T); // missing 32767, +2 across zero
        wrap.feed({7*T+1000,7*T+1000,0,32760});
        for(int i=1;i<=4;++i)wrap.pulse(i,(7+i)*T);
        wrap.finish();
        const auto s=wrap.host->sequenceSkewSnapshot();
        check(s.unresolvedFrames==1 && !s.originUnknown &&
              read(dir,"unresolved_manifest.jsonl").contains("\"triggerSeq\":32760"),"stray pre-wrap packet");
        for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch)
            verify(dir.path(),c,ch,{32762,32763,32764,32765,32766,0,1,2,3,4},4);
        std::cout<<"32766 to 0 with missing 32767, stray 32760 isolated, real samples intact\n";
    }
    QTemporaryDir d;Rig r(2);r.save(d.path());
    for(int i=1;i<=5;++i)r.pulse(19995+i,i*T);
    for(int i=1;i<=12;++i)r.pulse(i,(i+5)*T);
    auto before=r.host->sequenceSkewSnapshot();
    check(before.originUnknown && before.diagnosticFrames==48,"segment size");
    r.plan->end=18*T;
    r.plan=std::make_shared<paf8::ScanRun>();
    r.plan->plan.config.resize(2);r.plan->operation=2;
    r.plan->sent=19*T;r.plan->ack=19*T+10;r.plan->plan.hasDaq=true;r.plan->plan.pulses[7].period=T/20;
    std::atomic_store(&paf8::currentScan,r.plan);
    for(int i=1;i<=5;++i)r.pulse(12+i,(18+i)*T+1000);
    r.finish();
    check(!r.host->sequenceSkewSnapshot().originUnknown,"fresh verified run");
    auto manifest=read(d,"segment_manifest.jsonl");
    check(manifest.count('\n')==48,"segment manifest");
    int indices[4]={};
    for(auto line:manifest.split('\n')) if(!line.isEmpty()) {
        auto v=QJsonDocument::fromJson(line.toUtf8()).object();
        auto c=v["card"].toInt()-1;
        check(c>=0&&c<4&&v["triggerSeq"].toInt()==++indices[c]&&v["paired"].toBool(),"segment order");
        for(int ch=0;ch<2;++ch) {
            QFile f(d.filePath("_segments/session-1/request-1/"+v[ch?"B":"A"].toString()));
            check(f.open(QIODevice::ReadOnly) && f.size()==4,"segment paths");
            qfloat16 sample[2];check(f.read(reinterpret_cast<char*>(sample),4)==4,"pair");
            for(int i=0;i<2;++i)check(float(sample[i])==marker(c,indices[c],i,ch),"segment payload");
        }
    }
    std::cout<<"diagnostic=48 pairs=48 all samples OK; verified run restored\n";
}

static void edgeCases() {
    // The two cards share a startup control but the simulated plan is
    // incompatible with the subsequent measured step. Raw anchoring must
    // neither use the plan phase nor bypass the imaging half-period test.
    {
        QTemporaryDir d; Rig r(4,8,1,false,2); r.save(d.path());
        r.plan->plan.pulses[7].period=25000;
        for(int i=1;i<=9;++i) {
            for(int c=0;c<2;++c) {
                auto t=T+i*8000000+c*293800;
                r.feed({t,t,c,i});
            }
            if(i==1) {
                auto s=r.host->sequenceSkewSnapshot();
                check(r.host->normalizerSnapshot().currentPhysicalDistinctCount==1 &&
                      !s.directPassedGroups && !s.replayedGroups,"control position only");
            }
        }
        r.finish();
        for(int c=0;c<2;++c) for(int ch=0;ch<2;++ch)
            verify(d.path(),c,ch,{2,3,4,5,6,7,8,9},4);
        check(!r.host->sequenceSkewSnapshot().unresolvedFrames,"stale 2000 Hz plan raw positions");
        std::cout<<"control skew=293800ns plan=500000ns actual=8000000ns raw=8/8 first sync=0\n";
    }
    {
        QTemporaryDir d; Rig r(4); r.save(d.path());
        for(int i=1;i<=8;++i)r.pulse(i,i*T);
        auto other=std::make_shared<paf8::ScanRun>();
        other->plan.config.resize(2);other->plan.hasDaq=true;other->plan.pulses[7].period=T/20;
        other->sent=8*T;other->ack=8*T+10;other->operation=23;
        for(int c=0;c<4;++c) {
            if(c==3)std::atomic_store(&paf8::currentScan,other);
            r.feed({9*T,9*T,c,9});
        }
        r.finish();
        const auto s=r.host->sequenceSkewSnapshot();
        check(s.directPassedGroups+s.replayedGroups==8,"two different control identities");
        for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch)
            verify(d.path(),c,ch,{1,2,3,4,5,6,7,8,9},4);
        std::cout<<"conflicting operation blocked 1, raw A/B 9 per card OK\n";
    }
    for (int count:{1,2}) {
        QTemporaryDir d; Rig r(4); r.save(d.path());
        for(int i=1;i<=count;++i)for(int c=0;c<4;++c) {
            if(i==2 && c==3) continue;
            const auto t=i*T+(c==3?16000000:0);
            r.feed({t,t,c,i});
        }
        r.finish();
        auto s=r.host->sequenceSkewSnapshot();
        check(s.unresolvedFrames==1 && !s.replayedGroups && !s.directPassedGroups &&
              read(d,"unresolved_manifest.jsonl").contains("\"triggerSeq\":1"),"slow head without corroboration");
        check(!QFileInfo::exists(d.filePath("Card4_ChA_000.dat")),"no substituted first");
        std::cout<<"slow head no successor N="<<count<<" isolated=1 published=0\n";
    }
    for(int k:{0,1}){
        QTemporaryDir d;Rig r(4,12,k,true);r.save(d.path());
        for(int i=1;i<=12;++i)for(int c=0;c<4;++c){
            auto t=i*T+(i==1&&c==3?16000000:0);r.feed({t,t,c,i});
        }
        r.finish();
        std::vector<int> wanted;
        for(int i=k+1;i<=12;++i)wanted.push_back(i);
        for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch)verify(d.path(),c,ch,wanted,4);
        std::cout<<"first jitter K="<<k<<" per card="<<wanted.size()<<" A/B samples OK\n";
    }
    for(int mode:{0,1,2}) {
        QTemporaryDir d;Rig r(2);r.host->setRingImagingTriggerLimit(1);
        int calls=0;
        r.host->setImageEdgeSink([&](auto,bool first,bool last,auto){
            auto snap=r.host->sequenceSkewSnapshot();
            if(first&&last&&snap.measurementSession==1) ++calls;
            throw std::runtime_error("test observer");
        });
        r.feed({T,T,0,1});
        r.host->setRingImagingTriggerLimit(5);
        if(mode==0)r.host->pollPhysicalRoundTimeout(4*T);
        if(mode==1)r.save(d.path());
        r.host->endSession();
        check(calls==1,"frozen limit, first and last once");
        r.host->setImageEdgeSink({});
    }
    for(int side:{2,3}) {
        QTemporaryDir d;Rig r(4);r.save(d.path());
        r.disk[0]->setWriteFaultForTest(side);
        r.pulse(1,T);r.finish();
        check(r.errors && markdown(d).contains("正式 A/B 0"),"one-sided write fault");
    }
    std::cout<<"poll/save/stop callback reentry, exception, first=last, single-side failures OK\n";
}

static int runV4(std::string arg){
    std::cout<<std::unitbuf;
    if(arg=="limits")limitCases();
    else if(arg=="positions")positionCases();
    else if(arg=="segment")segmentCases();
    else if(arg=="edgecases")edgeCases();
    else if(arg=="switch"){change();switchFiles();}
    else if(arg=="sensitivity"){trial();back();cleanSwitch();}
    else if(arg=="tail")tail();
    else if(arg=="jitter")jitter();
    else if(arg=="gaps")groupGap();
    else if(arg=="reset")resets();
    else if(arg=="scope"){for(int m=0;m<6;++m)scopes(m);sameRoot();delayedReceipt();expiredScope();}
    else if(arg=="ledger"){capacity();across();}
    else if(arg=="callback")callbacks();
    else if(arg=="field"){Trace n,b;check(loadTrace(n,b),"ZIP");replayAuto(b,true);replayAuto(n,false);}
    else if(arg=="auto")autoCases();
    else if(arg=="probe")probes();
    else throw std::runtime_error("unknown group");
    waitFor([]{return scan::finishReports();});
    return failures?1:0;
}
