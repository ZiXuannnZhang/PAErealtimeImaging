// Adapted from v4 E1/E2/E3/E4/E9. Inspect production reports after real FIFO shutdown.
#include "PaimageAcquisition/ScanJournal.h"
#include "PaimageAcquisition/HostOutput.h"
#include "AcqConfig.h"
#include "FpgaController.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QProcess>
#include <QTemporaryDir>
#include <QDirIterator>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace paimage;
using namespace paf8;
using namespace std::chrono_literals;
void checkThat(bool condition) { if (!condition) throw std::runtime_error("probe assertion failed"); }
template<class F> void until(F ready) {
    auto end=std::chrono::steady_clock::now()+5s;
    while (!ready()) { checkThat(std::chrono::steady_clock::now()<end); std::this_thread::yield(); }
}

void raw(bool pressure,int mode) {
    QTemporaryDir tmp;tmp.setAutoRemove(false);std::cout<<"ROOT "<<tmp.path().toStdString()<<"\n"; checkThat(tmp.isValid());
    AcqConfig cfg; cfg.acqTimeNs=512;
    FileSaver a(0), b(1);
    DataProcessor da(0,nullptr,nullptr,cfg), db(1,nullptr,nullptr,cfg);
    std::promise<void> blocked,release;
    auto gate=release.get_future().share();
    std::mutex lock;
    std::vector<RawSaveReceipt> rows;
    std::vector<std::pair<std::shared_ptr<scan::Record>,RawSaveReceipt>> held;
    scan::intercept=[&](auto record,RawSaveReceipt e) {
        std::lock_guard<std::mutex> guard(lock);
        std::cout<<"source card="<<e.card+1<<" kind="<<int(e.kind)<<" id="<<e.eventId<<" admitted="<<e.totals.admitted
                 <<" confirmed="<<e.totals.confirmed<<" fragments="<<e.totals.fragments<<" queueFull="<<e.totals.queueFull<<"\n";
        if (e.card!=1) return false;
        held.emplace_back(record,e);
        return true;
    };
    HostOutput out(32,50,{&da,&db},{&a,&b},nullptr,nullptr,401,{},pressure?0.:1.,0,!pressure);
    SourceCore src({2,128,32,0},[&](Frame f){out.card(f);},{});
    src.setAssemblySink([&](auto c,auto s,auto i,auto t,auto q){out.assemblyStarted(c,s,i,t,q);});
    src.prepareStart(77);src.completeStart(true,1);out.setScanConfig(cfg);out.beginSession(77);out.start();
    auto g=out.startSaving(tmp.path(),1000,"probe",{},{},[&](int healthy,int){
        if(pressure && healthy==2){blocked.set_value();gate.wait();}
    },[&](const RawSaveReceipt& r){
        if(r.card!=1 || (std::string(r.event)!="round" && std::string(r.event)!="fragment"))return;
        std::lock_guard<std::mutex> guarded(lock);rows.push_back(r);
    });
    if(pressure) checkThat(blocked.get_future().wait_for(5s)==std::future_status::ready);
    else until([&]{return out.savingApplied(g);});
    int ingress=0;
    auto send=[&](int c,int seq,Time ms) {
        std::vector<uint8_t> p(1028); p[2]=uint8_t(seq);p[3]=uint8_t(seq>>8);
        checkThat(src.ingest(c,p.data(),p.size(),ms*1000000,++ingress)==Decision::Accepted);
    };
    if(pressure) {
        for(int t=1;t<=400;t++) send(1,t,t);
        send(0,401,401);
        out.pollPhysicalRoundTimeout(502000000);
        send(1,401,503);
        auto depth=out.cardDepth(1);
        release.set_value();
        std::cout<<"E1 blocked writer: card2 depth="<<depth<<" rejected="<<out.stats().saveQueueFull<<"\n";
    } else {
        send(0,10,1000);send(1,11,1010);send(0,12,1020);
        send(1,10,2100); // cached old frame, before timeout poll
        checkThat(out.pollPhysicalRoundTimeout(2200000000LL));
        send(1,12,2300); // cached, now after the seal
        std::cout<<"E2 late on either side of timeout poll\n";
    }
    auto end=out.stopSaving();until([&]{return out.savingApplied(end);});out.stop();
    scan::intercept={};
    checkThat(held.size()==2);
    if(mode==1)std::reverse(held.begin(),held.end());
    for(int pass=0;pass<=(mode==2);++pass)for(auto& [r,e]:held) {
        std::cout<<"mode="<<mode<<" deliver="<<e.eventId<<" kind="<<int(e.kind)<<"\n";
        scan::deliver(r,e);
    }
    checkThat(scan::drain());
    QFile md(tmp.filePath(QFileInfo(tmp.path()).fileName()+"_scandata.md"));
    checkThat(md.open(QIODevice::ReadOnly));
    auto text=QString::fromUtf8(md.readAll());
    checkThat(text.count("## 最终摘要")==1);
    auto last=text.mid(text.lastIndexOf("卡 2 完整帧"));
    checkThat(last.contains(pressure?"正式 A/B 400，隔离 0，分片拒收 1":"正式 A/B 1，隔离 2，分片拒收 0"));
    std::cout<<"disk summary=1 "<<last.toStdString()<<"\n";
    for(auto &r:rows) {
        auto &t=r.totals;
        std::cout<<"  session="<<r.round.measurementSession<<" gen="<<r.round.roundGeneration
        <<" card=2 "<<r.event<<" admitted="<<t.admitted<<" confirmed="<<t.confirmed
        <<" fragments="<<t.fragments<<" queueFull="<<t.queueFull<<" partial="<<t.partial<<"\n";
    }
    int normal[2]{},late[2]{};
    QDirIterator files(tmp.path(),{"Card2_*.dat"},QDir::Files,QDirIterator::Subdirectories);
    while(files.hasNext()) {
        auto name=files.next();QFile f(name);checkThat(f.open(QIODevice::ReadOnly));
        auto data=f.readAll();checkThat(data.size()%256==0);
        const auto base=QFileInfo(name).fileName();
        const int ch=base.startsWith(QStringLiteral("Card2_ChA_")) ? 0 : 1;
        checkThat(ch==0 || base.startsWith(QStringLiteral("Card2_ChB_")));
        if(QDir(tmp.path()).relativeFilePath(name).startsWith(QStringLiteral("_late/"))) late[ch]+=data.size()/256;
        else normal[ch]+=data.size()/256;
        std::cout<<"  "<<QDir(tmp.path()).relativeFilePath(name).toStdString()<<" bytes="<<data.size()<<"\n";
    }
    std::cout<<"  official A/B="<<normal[0]<<"/"<<normal[1]<<" isolated A/B="<<late[0]<<"/"<<late[1]<<"\n";
    checkThat(rows.size()==2 && rows[0].capture==rows[1].capture);
    for(int ch=0;ch<2;ch++)checkThat(normal[ch]==(pressure?400:1) && late[ch]==(pressure?0:2));
}
void timing() {
    PhysicalRoundNormalizer n(1);n.setStartupFilterTriggerCount(0);n.beginSession(77);
    SourceCore s({2,181,32,0},[&](Frame f){
        auto r=n.classify(77,f->trigger,f->first);
        std::cout<<"  card="<<f->card+1<<" first="<<f->first<<" closed="<<f->closed
        <<" newDistinct="<<r.newDistinct<<" gen="<<r.roundGeneration<<"\n";
    },{});
    s.prepareStart(77);s.completeStart(true,1);
    auto packet=[&](int c,int idx,int ms){
        std::vector<uint8_t> p(idx?12:1444);p[0]=idx;p[2]=42;
        s.ingest(c,p.data(),p.size(),ms*1000000LL,ms);
    };
    std::cout<<"E3 seq=42 START reference=100000000 ns\n";
    packet(0,0,99);packet(1,0,101);packet(1,1,102);packet(0,1,103);
    checkThat(n.snapshot().physicalDistinctObserved==1);
    for(int idle:{0,1000}) {
        int opened=0;
        PhysicalRoundNormalizer first(4000,[&](const auto& e){opened+=e.kind==PhysicalRoundEvent::Kind::RoundStarted;});
        SourceCore input({2,128,32,idle},[&](Frame f){first.classify(77,f->trigger,f->first);},{});
        input.prepareStart(77);input.completeStart(true,1);
        uint8_t p[1028]={0,0,9};
        for(int i=0;i<2;i++)input.ingest(i,p,sizeof p,1000000+i,1+i);
        input.poll(1100000000);
        std::cout<<"E4 startupIdleMs="<<idle<<" complete="<<input.counters().completeCards
        <<" bufferedCleared="<<input.counters().startupFilteredCards<<" RoundStarted="<<opened
        <<" Kfiltered="<<first.snapshot().currentStartupFilteredCount<<"\n";
    }
}

void reopenManual() {
    QTemporaryDir dir;dir.setAutoRemove(false);std::cout<<"ROOT "<<dir.path().toStdString()<<"\n";checkThat(dir.isValid());
    AcqConfig cfg;cfg.acqTimeNs=512;
    FileSaver saver(0);DataProcessor dp(0,nullptr,nullptr,cfg);
    HostOutput out(32,50,{&dp},{&saver},nullptr,nullptr,4000,{},0,1,true);
    SourceCore src({1,128,32,0},[&](Frame f){out.card(f);},{});
    out.setScanConfig(cfg);out.beginSession(91);out.start();src.prepareStart(91);src.completeStart(true,1);
    auto send=[&](int seq){
        uint8_t p[1028]={0,0,uint8_t(seq)};
        src.ingest(0,p,sizeof p,seq*1000000LL,seq);
    };
    send(1);
    for(int section=1;section<=3;section++){
        std::vector<RawSaveReceipt> events;
        auto gen=out.startSaving(dir.path(),100,"manual",{},{},{},[&](auto& r){events.push_back(r);});
        until([&]{return out.savingApplied(gen);});
        if(section!=2)send(section==1?2:3);
        auto end=out.stopSaving();until([&]{return out.savingApplied(end);});
        auto s=out.normalizerSnapshot();
        std::cout<<"E9 section="<<section<<" gen="<<s.roundGeneration<<" visible="<<s.currentPhysicalDistinctCount;
        for(auto &r:events) std::cout<<" "<<r.event<<"("<<r.totals.confirmed<<")";
        std::cout<<"\n";
    }
    out.stop();
    checkThat(scan::drain());
    QFile md(dir.filePath(QFileInfo(dir.path()).fileName()+"_scandata.md"));
    checkThat(md.open(QIODevice::ReadOnly));
    auto text=QString::fromUtf8(md.readAll());
    checkThat(text.count("## 最终摘要")==3 && text.count("正式 A/B 0，")==2 && text.count("正式 A/B 1，")==4);
    for(auto name:QDir(dir.path()).entryList({"*.dat"},QDir::Files,QDir::Name))
        std::cout<<"  "<<name.toStdString()<<" bytes="<<QFileInfo(dir.filePath(name)).size()<<"\n";
}

static QByteArray readFile(QString path) {
    QFile f(path);checkThat(f.open(QIODevice::ReadOnly));return f.readAll();
}
void journalTests() {
    QTemporaryDir t;
    t.setAutoRemove(false);
    std::cout<<"F ROOT "<<t.path().toStdString()<<"\n";
    QString base=t.filePath("pending");
    auto write=[](QString path,QByteArray data) {
        QFile f(path);checkThat(f.open(QIODevice::WriteOnly));checkThat(f.write(data)==data.size());
    };
    for(auto leaf:QStringList{"existing","empty","folder","replace","truncate","edit","move","interleave","占用"}) {
        auto dir=t.filePath(leaf);
        QDir().mkpath(dir);
        auto target=scan::target(dir);
        auto file=dir+"/"+leaf+"_scandata.md";
        scan::Journal j(base+"/"+leaf);
        auto add=[&](QString key,int rev){return j.append(target,key,rev,"test",QString("正式终值 400 中文 %1 %2").arg(key).arg(rev));};
        if(leaf=="existing" || leaf=="empty" || leaf=="folder") {
            if(leaf=="folder") QDir().mkpath(file);
            else write(file,leaf=="empty"?"":"sentinel");
            checkThat(!add("a",1));
            checkThat(leaf=="folder"?QFileInfo(file).isDir():readFile(file)==(leaf=="empty"?"":"sentinel"));
            std::cout<<"exclusive refused "<<leaf.toStdString()<<"\n";
            continue;
        }
        checkThat(add("a",1));
        auto first=readFile(file);
        if(leaf=="interleave") {
            checkThat(add("b",1) && add("a",2) && add("b",2));
            first=readFile(file);
            checkThat(add("a",2) && readFile(file)==first && first.count("<!-- committed")==4);
        }
        if(leaf=="占用") {
            { scan::Handle lock{CreateFileW(file.toStdWString().c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr)};
              checkThat(!add("a",2)); }
            checkThat(readFile(file)==first);
            j.retry();
            checkThat(readFile(file).count("<!-- committed")==2);
            std::cout<<"busy recovery PASS\n";
            continue;
        }
        if(leaf=="replace") {checkThat(QFile::rename(file,file+".old"));write(file,first);}
        else if(leaf=="move") {checkThat(QDir().rename(dir,dir+".old"));QDir().mkpath(dir);write(file,first);}
        else if(leaf=="truncate") write(file,first.left(6));
        else {first[1]='X';write(file,first);}
        auto before=readFile(file);
        checkThat(!add("a",3) && before==readFile(file));
        std::cout<<leaf.toStdString()<<" refused before=after "<<scan::hash(before).toStdString()<<"\n";
    }
}
#include "rounds.inc"
#include "recovery.inc"
#include "stress.inc"
#include "credibility.inc"
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);std::cout<<std::unitbuf;
    qInstallMessageHandler([](QtMsgType,const QMessageLogContext&,const QString& text){
        std::cerr<<text.toStdString()<<std::endl;
    });
    try {
        if(app.arguments().contains("--stress")) {stress();return 0;}
        for(int mode:{0,1,2}) raw(true,mode);
        raw(false,2);reopenManual();timing();journalTests();recovery();rounds();credibility();
        until([]{return scan::finishReports();});
        std::cout<<"PASS scan_control_test\n";
    } catch(const std::exception& e) { scan::holdWriter=false; std::cerr<<e.what()<<"\n";return 1; }
}
