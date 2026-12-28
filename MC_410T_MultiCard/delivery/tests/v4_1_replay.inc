#include <QRegularExpression>
namespace v41 {
using namespace std;
using P = paimage::ScopeExpiryProbe;
constexpr Time ms=1000000;
static int cases, failed;
template<class F> void test(string name,F f){
    ++cases;
    cout<<"CASE "<<name<<" ";
    try { f(); cout<<" PASS\n"; }
    catch(const exception &e){++failed;cout<<" FAIL "<<name<<" "<<e.what()<<"\n";}
}
static string key(initializer_list<Time> args){
    string s;
    for(auto v:args)s+="/"+to_string(v);
    return s;
}
static QString readFile(QString path){
    QFile f(path);check(f.open(QIODevice::ReadOnly),path.toStdString());
    return QString::fromUtf8(f.readAll());
}
static auto newRun(Time t,Time period,int operation){
    auto p=make_shared<paf8::ScanRun>();
    p->plan.config.resize(2);p->plan.hasDaq=true;p->operation=operation;
    p->sent=t-900000;p->ack=t-800000;p->plan.pulses[7].period=period/20;
    return p;
}
static void isolatedJitter(){
    for(int ack:{0,1})test("jitter"+key({ack}),[&]{
        Rig r(2);r.plan->ack=ack;
        vector<int> out;bool reviewing=false;
        r.host->onPushSync=[&](int n){out.push_back(n);};
        for(int i=1;i<=16;++i)for(int c=0;c<4;++c){
            auto t=i*T+((i==8&&c==3)?13*ms:c*1000);
            r.feed({t,t,c,i});
            reviewing|=r.host->sequenceSkewSnapshot().rechecking;
        }
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        cout<<"review="<<reviewing<<" published="<<out.size()<<" delay="<<s.maxReplayDelayNs;
        check(reviewing&&!s.rechecking&&!s.detected&&s.trustedPeriodNs==T&&out.size()==16&&s.maxReplayDelayNs<=4*T,"review/replay");
        for(int i=0;i<16;++i)check(out[i]==i+1,"order");
    });
}
static void r01(){
    Rig r(2);
    for(auto [a,b]:vector<pair<int,int>>{{40,40},{10,40},{20,40},{40,80},{40,200}})
    for(int mode:{0,1,2})for(int omit=0;omit<4;++omit)for(int rank=0;rank<4;++rank)
    for(int spacing:{0,1000})test("Hz/mode/card/rank/ns"+key({a,b,mode,omit+1,rank+1,spacing}),[&]{
        Time old=1000000000/a,next=1000000000/b;
        r.plan=newRun(ms,old,1);if(!mode)r.plan->ack=0;
        atomic_store(&paf8::currentScan,r.plan);r.begin();
        map<pair<int,Time>,int> truth;
        int wrong=0,later=0,good=0;
        r.host->onMembers=[&](const auto& frames){
            int n=truth.at({0,frames.front()->first});
            bool mixed=false;
            for(auto& f:frames)mixed|=truth.at({f->card,f->first})!=n;
            if(mixed){++wrong;later+=frames.front()->trigger!=12;}else ++good;
        };
        // At 10 Hz external inference needs 300 ms, longer than the first
        // bootstrap deadline. Use a real preceding pulse to train the clock.
        for(int i=(a==10&&!mode?0:1);i<=26;++i){
            Time t=3000000000LL+min(i,12)*old+max(0,i-12)*next;
            if(i==13&&mode==2){
                r.plan->end=t-ms;r.plan=newRun(t,next,2);atomic_store(&paf8::currentScan,r.plan);
            }
            for(int j=0;j<4;++j){
                int c=j==rank?omit:(j<rank?j:j-1);
                if(j!=rank&&c>=omit)++c;
                if(i==12&&c==omit)continue;
                Time at=t+j*spacing;truth[{c,at}]=i;
                r.feed({at,at,c,i-(c==omit&&i>12),i});
            }
        }
        r.host->endSession();r.host->onMembers={};auto s=r.host->sequenceSkewSnapshot();
        cout<<"good="<<good<<" wrong="<<wrong<<" later="<<later<<" lock="<<s.detectedAtNs<<" period="<<s.trustedPeriodNs;
        check(good>=11&&!later&&!wrong,"switch window");
    });
    isolatedJitter();
    test("V03",[]{change(true);check(!failures,"V03");});
}
static void setupAuto(Rig&r,AutoSaveRoundCoordinator&co,QString root){
    co.configure(root,0);auto start=co.beginSession(0);
    r.host->setMeasurementSessionBinder([&co](auto s){return co.bindMeasurementSession(s).newSessionGen;});
    r.host->setSaveSessionResolver([&co](auto s,auto g){return co.resolveRound(s,g).sessionGen;});
    r.begin();
    scan::Request req;req.resolve=co.scanResolver();req.request=1;req.automatic=co.requestId();
    auto id=r.host->startSaving(start.directory,1000,"",co.directoryResolver(),{},{},{},{},req);
    waitFor([&]{return r.host->savingApplied(id);});
}
static void r02(){
    constexpr Time limit=2000*ms;
    for(int miss:{-1,0,3})for(Time gap:{300*ms,1999*ms,limit-1,limit,limit+1,3000*ms})
    for(int next:{11,101})for(int poll:{0,1})for(int automatic:{0,1})
    test("missing/gap/next/poll/auto"+key({miss+1,gap,next,poll,automatic}),[&]{
        QTemporaryDir d;AutoSaveRoundCoordinator co;int count=0,timeout=0;
        Rig r(2,10,0,false);r.plan->ack=0;
        r.boundarySink=[&](auto&e){
            if(e.kind==PhysicalRoundEvent::Kind::TimeoutBoundary)++timeout;
            if(e.kind!=PhysicalRoundEvent::Kind::CountBoundary)return;
            ++count;
            if(automatic)check(co.commitBoundary(e.measurementSession,e.roundGeneration,AutoSaveBoundaryKind::Count,"r02").committed,"auto commit");
        };
        if(automatic)setupAuto(r,co,d.path());else r.save(d.path());
        for(int i=1;i<=10;++i)r.pulse(i,i*T,0,i==10?miss:-1);
        r.now=10*T+gap;if(poll)r.host->pollPhysicalRoundTimeout(r.now);
        for(int i=0;i<6;++i)r.pulse(next+i,10*T+gap+i*T);
        r.finish();auto s=r.host->sequenceSkewSnapshot();
        QString dir=automatic?co.resolveRound(r.session,1).directory:d.path();
        bool accept=next==11||gap>=limit;
        cout<<"count="<<count<<" timeout="<<timeout<<" unresolved="<<s.unresolvedFrames<<" rows=";
        bool sizes=true;
        for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch){
            auto path=QDir(dir).filePath(QString("Card%1_Ch%2_00%3.dat").arg(c+1).arg(ch?"B":"A").arg(!automatic?1:0));
            auto bytes=QFileInfo(path).size();cout<<bytes/4<<",";
            sizes&=bytes==(accept?24:0);
            if(bytes==24)verify(dir,c,ch,{next,next+1,next+2,next+3,next+4,next+5},2,!automatic);
        }
        check(count==1&&!timeout&&sizes&&s.unresolvedFrames==(accept?0:24),"Count routing");
        if(automatic)check(!dir.isEmpty()&&dir!=co.resolveRound(r.session,0).directory&&QDir(d.path()).entryList(QDir::Dirs|QDir::NoDotAndDotDot).size()==2,"auto directories");
    });
}
static void shortRound(int n,int phase,Time delay,bool report){
    QTemporaryDir d;Rig r(2);r.plan->ack=0;r.save(d.path());
    for(int i=1;i<=n;++i)for(int c=0;c<4;++c){
        Time t=i*T+(c==3?delay:c==2?(delay>=10*ms?750000:min(delay,1100000*Time(1))):c*500000);
        r.feed({t,t,c,i});
    }
    Time end=r.now;
    if(phase==-1)r.host->pollPhysicalRoundTimeout(r.now=end+240*ms);
    if(phase>=0)for(int k=phase;k<=400;k+=20)r.host->pollPhysicalRoundTimeout(r.now=end+k*ms);
    r.finish();auto s=r.host->sequenceSkewSnapshot();auto md=markdown(d);
    cout<<"un="<<s.unresolvedFrames<<" published="<<s.directPassedGroups+s.replayedGroups<<" "<<md.mid(md.lastIndexOf("同步状态"),22).toStdString();
    if(report){check(md.contains("同步状态 1，本圈未完整 1")&&md.contains("成像输入 未完整"),"cold summary");return;}
    if(n<4)check(!s.trustedPeriodNs&&!s.directPassedGroups&&!s.replayedGroups,"cold imaging");
    if(delay>=10*ms){check(s.unresolvedFrames&&read(d,"*.jsonl").contains("\"card\":4"),"late isolation");return;}
    vector<int> seq(n);iota(seq.begin(),seq.end(),1);
    for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch)verify(d.path(),c,ch,seq,2);
    check(!s.unresolvedFrames,"short raw");
}
static void r03(){
    for(int phase:{-2,-1,0,5,10,15}){
        for(int n=1;n<=4;++n)test("short"+key({n,phase}),[&]{shortRound(n,phase,1600000,false);});
        for(Time t:{ms,10*ms,16*ms})test("edge"+key({t,phase}),[&]{shortRound(t==ms?3:1,phase,t,false);});
    }
}
static void r04(){
    for(int mode:{0,1,2})test(mode==2?"prior existing directory":mode?"prior session":"index failure",[&]{
        const bool prior=mode!=0;
        QTemporaryDir d;promise<void> entered,release;auto gate=release.get_future().share();
        atomic<bool> armed{false},expired{false};atomic<int> fault{},rejected{},full{},receipts{};
        Rig r(2);
        r.disk[0]->setOpenRaceForTest([&](auto,auto){
            if(!armed.exchange(false))return;
            entered.set_value();expired=gate.wait_for(15s)!=future_status::ready;
        });
        auto id=r.host->startSaving(d.path(),1000,"",{},[&](auto&v){
            if(!v.cardId){fault+=int(v.ioFault);rejected+=int(v.rejected);}
        },{},[&](auto&e){if(e.kind==RowKind::Unresolved){full+=e.totals.queueFull;++receipts;}});
        waitFor([&]{return r.host->savingApplied(id);});
        if(prior){
            for(int i=1;i<=4;++i)r.pulse(i,i*T);
            r.feed({4*T+1000,4*T+1000,0,102});r.host->endSession();
            waitFor([&]{return read(d,"unresolved_manifest.jsonl").count('\n')==1&&QFileInfo(d.filePath("_unresolved/session-1/request-1/request.md")).size()>0;});
            r.begin();
        }
        auto path=d.filePath(QString("_unresolved/session-%1/request-1/request.md").arg(r.session));
        if(!prior)check(QDir().mkpath(path),"index collision");
        if(mode==2)check(QDir().mkpath(QFileInfo(path).absolutePath()),"empty session directory");
        armed=true;r.pulse(1,T);check(entered.get_future().wait_for(3s)==future_status::ready,"writer latch");
        for(int i=2;i<=405;++i)r.pulse(i,i*T);
        auto depth=r.host->cardDepth(0);
        r.feed({405*T+100000,405*T+100000,0,9999});r.now=410*T;r.host->pollPhysicalRoundTimeout(r.now);
        release.set_value();waitFor([&]{return !r.host->cardDepth(0);});
        // Wait for the queued audit callback, including any fault it produces.
        waitFor([&]{return receipts==1+int(prior);});
        for(int i=406;i<=410;++i)r.pulse(i,(i+5)*T);
        r.finish();
        cout<<"depth="<<depth<<" ioFault="<<fault<<" rejected="<<rejected<<" queueFull="<<full;
        bool ok=true;
        for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch){
            QFile f(d.filePath(QString("Card%1_Ch%2_00%3.dat").arg(c+1).arg(ch?"B":"A").arg(int(prior))));
            check(f.open(QIODevice::ReadOnly),"DAT");auto data=f.readAll();
            int found=0;
            for(int j=0;j+4<=data.size();j+=4){
                qfloat16 x[2];memcpy(x,data.constData()+j,4);
                if(found<5&&float(x[0])==marker(c,406+found,0,ch)&&float(x[1])==marker(c,406+found,1,ch))++found;
            }
            cout<<" "<<found;ok&=found==5;
        }
        if(prior){
            auto text=readFile(path);cout<<" index="<<text.toStdString();
            check(!text.contains("](unresolved_manifest")&&text.contains("清单 未生成")&&text.contains("queue_full")&&
                  text.contains(QRegularExpression("当前目录[^0-9]*0"))&&text.contains(QRegularExpression("请求总?累计[^0-9]*1")),"directory receipts");
        }
        check(depth&&!expired&&ok&&!fault&&rejected&&full==1&&r.host->sequenceSkewSnapshot().unresolvedFrames==1,"queue rejection and recovery");
    });
}
static void segmentData(QTemporaryDir& d){
    auto lines=read(d,"segment_manifest.jsonl");check(lines.count('\n')==48,"segment size");
    int index[4]{};
    for(auto line:lines.split('\n',Qt::SkipEmptyParts)){
        auto v=QJsonDocument::fromJson(line.toUtf8()).object();int c=v["card"].toInt()-1;
        check(c>=0&&c<4&&v["triggerSeq"].toInt()==++index[c]&&v["paired"].toBool(),"segment order");
        for(int ch=0;ch<2;++ch){
            QFile f(d.filePath("_segments/session-1/request-1/"+v[ch?"B":"A"].toString()));
            qfloat16 x[2];check(f.open(QIODevice::ReadOnly)&&f.size()==4&&f.read((char*)x,4)==4,"segment file");
            for(int i=0;i<2;++i)check(float(x[i])==marker(c,index[c],i,ch),"segment marker");
        }
    }
    for(int n:index)check(n==12,"segment count");
}
static void r05(){
    for(Time t:{T,5*ms})for(bool reset:{false,true})for(bool late:{false,true})for(bool stop:{true,false})
    test("period/reset/late/stop"+key({t,reset,late,stop}),[&]{
        Rig r(200);r.plan->plan.pulses[7].period=t/20;
        struct Packet{Time at;int c,i,k;};
        vector<Packet> q;int first=reset?6:7;
        Time close=(first+1)*t+(t==T?3:1)*ms;
        for(int i=1;i<=14;++i)for(int c=0;c<4;++c){
            if(i==6&&!reset)continue;
            Time a=i*t+c*1000,b=a+100000;
            if(i==first&&c==3){b=close;if(late)a=b-100000;}
            if(i==first+1&&c==3){a=i*t+4*ms;b=a+100000;}
            q.push_back({a,c,i,0});q.push_back({b,c,i,1});
        }
        sort(q.begin(),q.end(),[](auto x,auto y){return x.at<y.at;});
        for(auto p:q){
            if(stop&&p.at>close)break;
            r.now=p.at;int n=reset?(p.i<=5?19995+p.i:p.i-5):p.i;
            uint8_t bytes[1444]{};bytes[0]=p.k;bytes[2]=n;bytes[3]=n>>8;
            check(r.source->ingest(p.c,bytes,p.k?164:1444,r.now,++r.ingress)==Decision::Accepted,"packet");
        }
        auto n=r.host->normalizerSnapshot();bool pending=P::positions(*r.host).pending();
        r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
        cout<<"pending="<<pending<<" span="<<n.span<<" diag="<<s.diagnosticFrames<<" un="<<s.unresolvedFrames;
        if(late)check(s.unresolvedFrames&&!s.originUnknown,"late first must isolate");
        else check(!pending&&!s.unresolvedFrames&&(reset?(s.originUnknown&&s.diagnosticFrames==(stop?7:36)):
              (!s.originUnknown&&n.span==(stop?8:14)&&n.physicalDistinctObserved+1==n.span)),"overlap");
    });
    for(int last:{50,60,65,66,32767})test("reset"+key({last}),[&]{
        QTemporaryDir d;Rig r(2);r.save(d.path());
        for(int i=1;i<=5;++i)r.pulse(last-5+i,i*T);
        for(int i=1;i<=12;++i)r.pulse(i-(last==32767),(5+i)*T);
        r.finish();auto s=r.host->sequenceSkewSnapshot();
        cout<<"diag="<<s.diagnosticFrames<<" un="<<s.unresolvedFrames<<" pass="<<s.directPassedGroups+s.replayedGroups;
        check(!s.unresolvedFrames,"unresolved");
        if(last==32767)check(!s.originUnknown&&!s.diagnosticFrames&&s.directPassedGroups+s.replayedGroups==17,"wrap");
        else{check(s.originUnknown&&s.diagnosticFrames==48,"reset");segmentData(d);}
    });
}
static void r06(){
    for(int us:{5000,6000,8000,10000,12500,1200})test("pair-us"+key({us}),[&]{
        Time t=us==1200?5*ms:T;
        QTemporaryDir d;Rig r(2,10,0,false);r.plan->plan.pulses[7].period=t/20;r.save(d.path());
        vector<int> seq[2][4];
        for(int i=1;i<=14;++i){
            vector<pair<Time,int>> batch;
            for(int c=0;c<4;++c)if(i!=5||c>=2)batch.emplace_back(i*t+c*1000+(i==6&&!c?us*1000:0),c);
            sort(batch.begin(),batch.end());
            for(auto [at,c]:batch){seq[(i-1)/10][c].push_back(i);r.feed({at,at,c,i-(c<2&&i>5),i});}
        }
        r.finish();auto s=r.host->sequenceSkewSnapshot();
        cout<<"un="<<s.unresolvedFrames<<" lock="<<s.detected<<" pass="<<s.directPassedGroups+s.replayedGroups;
        check(s.detected&&s.directPassedGroups+s.replayedGroups==4&&s.unresolvedFrames==(us==12500?18:0),"paired evidence");
        if(us!=12500)for(int j=0;j<2;++j)for(int c=0;c<4;++c)for(int ch=0;ch<2;++ch)verify(d.path(),c,ch,seq[j][c],2,j);
    });
}
static void r07(){
    for(bool conflict:{true,false})test(conflict?"operation23":"K1",[&]{
        QTemporaryDir d;Rig r(2,2400,!conflict);r.save(d.path());
        auto other=newRun(5*T,T,23);
        for(int i=1;i<=8;++i)for(int c=0;c<4;++c){
            atomic_store(&paf8::currentScan,conflict&&i==5&&c==3?other:r.plan);
            r.feed({i*T,i*T,c,i});
        }
        r.finish();auto s=r.host->sequenceSkewSnapshot();auto text=markdown(d);
        cout<<text.mid(text.lastIndexOf("同步状态"),160).toStdString();
        check(s.sourceCandidates==8&&s.directPassedGroups+s.replayedGroups==7&&
              !s.blockedConfirmedSkewGroups&&s.filteredOtherGroups==!conflict&&
              s.droppedUnconfirmedTimeoutGroups==conflict&&text.contains("同步入队/消费/淘汰/未交付 7/7/0/0"),"conservation");
        if(conflict)check(s.directPassedGroups==3&&s.replayedGroups==4&&text.contains("本圈未完整 1")&&text.contains("成像输入 未完整"),"conflict prefix");
        else check(text.contains("本圈未完整 0")&&text.contains("成像输入 已核对"),"K report");
    });
    for(bool replay:{false,true})for(int ns:{-1,0,1})test("replay/ns"+key({replay,ns}),[&]{
        int calls=0,seen=0;Time published=-1,deadline=-1;int64_t reliable=-2;uint64_t queued=0;
        Rig r(2);auto& h=*r.host;
        int target=replay?1:5;
        auto settle=P::admission(h).settled;
        P::admission(h).settled=[&](const auto& g,auto outcome,bool mismatch){
            settle(g,outcome,mismatch);
            if(g.seq!=target)return;
            ++seen;deadline=g.deadline;published=g.publishNs;
            auto& row=P::ledger(h).at(0);reliable=row.lastReliable;queued=row.output->queued;
        };
        r.beforeSync=[&](int seq){
            if(seq!=(replay?2:5))return;
            P::clock(h)=[&]()->Time{return ++calls==1?r.now:(target*T+200000000)+ns;};
        };
        for(int i=1;i<=(replay?2:5);++i)r.pulse(i,i*T);
        P::clock(h)=[&]{return r.now;};auto s=h.sequenceSkewSnapshot();
        cout<<"seen="<<seen<<" deadline="<<deadline<<" publish="<<published<<" reliable="<<reliable<<" queued="<<queued<<" expired="<<s.droppedUnconfirmedTimeoutGroups;
        check(seen==1&&calls>=2&&deadline==(target*T+200000000)&&published==(ns>0?0:deadline+ns)&&
              reliable==target-1-(ns>0)&&queued==uint64_t(target-(ns>0))&&s.droppedUnconfirmedTimeoutGroups==unsigned(ns>0)&&!s.filteredOtherGroups,"publish deadline");
    });
}
static void field(const Trace& trace,int phase,bool report){
    QTemporaryDir d;Rig r(200);r.trace=&trace;
    if(report)r.save(d.path());
    int last=0;
    r.host->onPushSync=[&](int seq){++last;check(seq==last,"field order expected="+to_string(last)+" got="+to_string(seq));};
    Time next=trace.cards.front().now+phase*ms;
    for(auto e:trace.cards){
        while(next<e.now){r.now=next;r.host->pollPhysicalRoundTimeout(next);next+=20*ms;}
        if(report&&r.host->cardDepth(e.card)>100)waitFor([&]{return r.host->cardDepth(e.card)<48;});
        if(last-r.delivered>80)waitFor([&]{return last-r.delivered<40;});
        r.feed(e);
    }
    if(report)r.finish();else r.host->endSession();
    auto s=r.host->sequenceSkewSnapshot();
    for(const auto& entry:P::ledger(*r.host)){
        const auto& row=entry.second.status;
        cout<<" gen="<<entry.first<<" direct="<<row.directPassedGroups<<" replay="<<row.replayedGroups
            <<" drop="<<row.droppedUnconfirmedTimeoutGroups<<" peak="<<row.peakHeldGroups<<" wait="<<row.maxReplayDelayNs;
    }
    check(!s.droppedUnconfirmedTimeoutGroups&&!s.detected&&!s.provenMismatchedGroups,"field admission");
    cout<<" phase="<<phase<<" ordered="<<last<<" maxReady="<<s.maxReplayDelayNs<<" evicted="<<s.syncEvictedFrames;
    check(last==7200&&s.sourceCandidates==7200&&s.maxReplayDelayNs<=4*T&&!s.syncEvictedFrames&&!s.unresolvedFrames,"field timing");
    if(report){
        auto md=read(d,"*_scandata.md");
        bool frozen=true;
        for(int j=0;j<2;++j){
            auto anchor=QString("起止 ns %1/").arg(trace.cards.at(j*9600).first);
            bool hit=false;
            for(auto line:md.split('\n'))if(line.contains(anchor)){
                cout<<line.left(100).toStdString();hit=true;
                frozen&=line.contains("同步状态 0")&&line.contains("/25000000，候选");
            }
            check(hit,"missing round summary");
        }
        check(frozen,"field frozen");
    }
}
static void r08(){
    test("timeout",[]{
        QTemporaryDir d;Rig r(2);r.save(d.path());for(int i=1;i<=6;++i)r.pulse(i,i*T);
        check(r.host->pollPhysicalRoundTimeout(r.now=3000*ms),"timeout");
        r.finish();auto md=markdown(d);cout<<md.mid(md.lastIndexOf("同步状态"),115).toStdString();
        check(md.contains("同步状态 0，本圈未完整 0")&&md.contains("/25000000，候选"),"timeout summary");
    });
    test("late skew",[]{
        QTemporaryDir d;Rig r(2,6,0,false);r.save(d.path());
        for(int i=1;i<=12;++i)for(int c=0;c<4;++c){
            Time at=i*T+((i==6&&c==3)?13*ms:c*1000);r.feed({at,at,c,i+(i>=7&&c>=2)});
        }
        r.finish();auto text=markdown(d);int hit=0;
        auto parts=text.split("同步状态 ");
        for(int i=1;i<parts.size();++i){
            auto section=parts[i].section("同步入队",0,0);
            if(!section.contains("起止 ns 25000000/"))continue;
            ++hit;cout<<section.left(155).toStdString();
            check(section.startsWith("2，本圈未完整 1")&&section.contains("6/3/2/1/")&&
                  !section.contains("参考卡")&&!section.contains("偏移")&&!section.contains("/250000000")&&
                  section.contains(QRegularExpression("锁定 ns [0-9]+/0，")),"later lock leaked");
        }
        check(hit&&r.host->sequenceSkewSnapshot().detected,"old round not found");
        check(text.contains("尾组因后续失步锁未交付") && text.contains("同步状态 3，本圈未完整 1"),
              "tail and subsequent lock attribution");
    });
    for(int n:{1,2,3})for(int phase:{-2,0})test("cold"+key({n,phase}),[&]{shortRound(n,phase,1600000,true);});
    test("field summaries",[]{Trace n,b;check(loadTrace(n,b),"ZIP");field(n,0,true);});
}
static void scope(){
    QTemporaryDir old,fresh;future<void> pending;atomic<int> calls{},rejected{},newCalls{};bool unlocked=false;
    Rig r(4);
    auto id=r.host->startSaving(old.path(),1000,"",{},[&](auto&v){rejected+=int(v.rejected);},{},[&](auto&e){
        if(string(e.event)!="scope_expired")return;
        if(++calls!=1)return;
        promise<void> ready;auto signal=ready.get_future();
        pending=async(launch::async,[&,p=move(ready)]()mutable{p.set_value();r.host->sequenceSkewSnapshot();});
        signal.wait();unlocked=pending.wait_for(30ms)==future_status::ready;
    });
    waitFor([&]{return r.host->savingApplied(id);});
    for(int i=1;i<=4;++i)r.pulse(i,i*T);
    r.feed({4*T+1000,4*T+1000,0,102});P::run(*r.host);
    check(pending.valid(),"expiry");pending.get();
    id=r.host->startSaving(fresh.path(),1000,"",{},[&](auto&v){newCalls+=int(v.rejected);},{},[&](auto&e){if(string(e.event)=="scope_expired")++newCalls;});
    waitFor([&]{return r.host->savingApplied(id);});
    r.pulse(5,5*T);r.finish();
    cout<<"snapshot30="<<unlocked<<" old="<<calls<<" rejected="<<rejected<<" new="<<newCalls;
    check(unlocked&&calls==1&&rejected==1&&!newCalls,"expiry callback");
}
static void links(bool fault,bool segment){
    QTemporaryDir d;Rig r(2);r.save(d.path());
    QString base=segment?"_segments":"_unresolved";
    auto index=d.filePath(base+"/session-1/request-1/request.md");
    if(fault)check(QDir().mkpath(index),"index collision");
    for(int i=1;i<=5;++i)r.pulse(segment?19995+i:i,i*T);
    if(segment)for(int i=1;i<=12;++i)r.pulse(i,(5+i)*T);
    else r.feed({5*T+1000,5*T+1000,0,102});
    r.finish();
    QDirIterator it(d.path(),{"*_scandata.md"},QDir::Files,QDirIterator::Subdirectories);
    check(it.hasNext(),"scan");auto path=it.next();auto text=readFile(path);
    if(fault){
        check(QFileInfo(index).isDir()&&read(d,"*_manifest.jsonl").count('\n')>=1&&!text.contains("request.md"),"false backlink");
        return;
    }
    auto request=readFile(index);
    auto resolve=[](QString from,QString md,QString suffix){
        auto m=QRegularExpression("\\]\\(([^)]+?" +suffix+"|"+suffix+")\\)").match(md);
        check(m.hasMatch()&&QDir::isRelativePath(m.captured(1)),"missing relative link "+suffix.toStdString());
        return QDir::cleanPath(QFileInfo(from).dir().filePath(m.captured(1)));
    };
    auto manifest=resolve(index,request,segment?"segment_manifest.jsonl":"unresolved_manifest.jsonl");
    auto rows=readFile(manifest);check(rows.count('\n')==(segment?48:1),"manifest length");
    for(auto line:rows.split('\n',Qt::SkipEmptyParts))check(QJsonDocument::fromJson(line.toUtf8()).object()["paired"].toBool(),"pair");
    check(resolve(path,text,"request.md")==QDir::cleanPath(index),"original round link");
}
// Read-only views for the two queues. Keep these probes out of the product ABI.
template<class Tag,auto Member>struct MemberAccess{
    friend auto member(Tag){return Member;}
};
struct Lanes{friend auto member(Lanes);};
struct Queue{friend auto member(Queue);};
template struct MemberAccess<Lanes,&CommonRoundTracker::lanes_>;
template struct MemberAccess<Queue,&SyncAdmission::queue_>;
static void binding(){
    Rig r(2);auto& h=*r.host;
    for(int i=1;i<=4;++i)r.pulse(i,i*T);
    r.pulse(7,5*T); // +3 after T is pending, not a collective reset
    auto& queue=P::admission(h).*member(Queue{});
    auto& lanes=P::positions(h).*member(Lanes{});
    check(queue.size()==1&&P::positions(h).pending(),"real held candidate");
    const auto id=queue.front().id;const auto ready=queue.front().ready;
    auto inspect=[&](Time expected){
        check(queue.size()==1&&queue.front().id==id&&id==5&&queue.front().ready==ready&&
              queue.front().deadline==expected&&queue.front().initialDeadline==ready+200000000,"candidate deadline");
        int bound=0;
        for(auto&f:queue.front().frames){
            auto& lane=lanes.at(f->card);
            if(find(lane.held.begin(),lane.held.end(),f)==lane.held.end())continue;
            ++bound;
            auto it=lane.deadlines.find(f.get());
            cout<<" id="<<id<<" card="<<f->card<<" candidate="<<expected<<" lane="<<(it==lane.deadlines.end()?0:it->second);
            check(it!=lane.deadlines.end()&&it->second==expected,"binding");
        }
        check(bound>=1,"no bound member");
    };
    check(ready==5*T,"ready");inspect(ready+200000000);
    // Inject a newly proven shorter period between submit and the production poll.
    auto& s=P::monitor(h).status;
    r.now=ready;
    for(Time period:{2*T,T}){
        s.trustedPeriodNs=period;++s.periodVersion;
        ++r.now;h.pollPhysicalRoundTimeout(r.now,nullptr,r.now);inspect(ready+200000000);
    }
    s.trustedPeriodNs=T/2;++s.periodVersion;
    ++r.now;h.pollPhysicalRoundTimeout(r.now,nullptr,r.now);
    inspect(ready+100000000);
    s.trustedPeriodNs=T;++s.periodVersion;
    ++r.now;h.pollPhysicalRoundTimeout(r.now,nullptr,r.now);inspect(ready+100000000);
}
// V4 does not yet carry secondary round references.
template<class Row>static bool references(const Row&,uint64_t,...){return false;}
template<class Row>static auto references(const Row& row,uint64_t id,int)
    -> decltype(row.crossRoundCandidateIds,row.crossRoundAffected,bool()){
    return row.crossRoundAffected&&count(row.crossRoundCandidateIds.begin(),row.crossRoundCandidateIds.end(),id)==1;
}
static void crossRound(){
    QTemporaryDir d;Rig r(2,6,0,false);r.save(d.path());
    uint64_t ownerId=0;
    auto settle=P::admission(*r.host).settled;
    P::admission(*r.host).settled=[&](auto& g,auto outcome,bool mismatch){
        if(g.seq==6&&mismatch)ownerId=g.id;
        settle(g,outcome,mismatch);
    };
    r.inspectSync=[&](int seq,const vector<Frame>& frames){
        if(seq!=6)return;
        auto &converter=P::converter(*r.host);
        for(int c:{2,3}){
            auto n=converter.normalization(frames[c]);check(n&&n->roundGeneration==0,"source owner");
            n->roundGeneration=1;n->logicalTriggerIndex=0;converter.tagNormalization(frames[c],*n);
        }
    };
    for(int i=1;i<=12;++i)r.pulse(i,i*T);
    r.finish();auto& rows=P::ledger(*r.host);auto md=markdown(d);
    auto& a=rows.at(0);auto& b=rows.at(1);
    cout<<"candidateId="<<ownerId<<" owner="<<a.status.sourceCandidates<<" other="<<b.status.sourceCandidates<<" incomplete="<<md.count("本圈未完整 1");
    check(a.status.sourceCandidates==6&&b.status.sourceCandidates==6&&a.status.provenMismatchedGroups==1&&
          r.host->sequenceSkewSnapshot().sourceCandidates==12&&ownerId==6&&references(b,ownerId,0)&&a.terminal&&b.terminal,"cross-round id");
    check(md.contains("跨圈候选 candidateId=6 归属") && md.contains("跨圈候选 candidateId=6 受影响"),
          "original and affected report links");
    for(auto at:{T,7*T}){
        bool found=false;
        for(auto line:md.split('\n'))if(line.contains(QString("起止 ns %1/").arg(at))&&line.contains("本圈未完整 1"))found=true;
        check(found,"affected summary");
    }
}
static void version(bool changePeriod){
    Rig r(2);vector<int> passed;
    r.host->onPushSync=[&](int seq){passed.push_back(seq);};
    for(int i=1;i<=8;++i)for(int c=0;c<4;++c){
        Time at=i*T+(i==8&&c==3?13*ms:0);r.feed({at,at,c,i});
    }
    auto& queue=P::admission(*r.host).*member(Queue{});
    check(!queue.empty()&&queue.front().seq==8,"pending wide group");
    auto version=queue.front().version;
    auto t=changePeriod?T/2:T;
    Time first=9*T;
    r.plan->end=first-ms;r.plan=newRun(first,t,2);atomic_store(&paf8::currentScan,r.plan);
    for(int i=9;i<=16;++i)r.pulse(i,first+(i-9)*t);
    r.host->endSession();auto s=r.host->sequenceSkewSnapshot();
    cout<<"version="<<version<<"->"<<s.periodVersion<<" period="<<s.trustedPeriodNs<<" pub8="<<count(passed.begin(),passed.end(),8)<<" unconfirmed="<<s.droppedUnconfirmedTimeoutGroups;
    check(s.periodVersion!=version&&s.trustedPeriodNs==t&&count(passed.begin(),passed.end(),16)==1&&
          !count(passed.begin(),passed.end(),8)&&s.droppedUnconfirmedTimeoutGroups>=1,"old span or identity");
}
static void frequencyOnly(){
    // No plan and no run change. Feed a proven period update while a wide
    // candidate still has its original position and absolute deadline.
    CardSequenceSkewMonitor monitor;monitor.begin(4,1);
    auto& s=monitor.status;s.trustedPeriodNs=T;s.periodSource=PeriodSource::ExternalInferred;
    s.periodVersion=1;s.state=SyncAdmissionState::Synced;
    SyncAdmission admission;vector<int> out;
    auto lookup=[](Frame f){return SyncAdmission::Position{{1,0},f->trigger-1};};
    auto send=[&](uint16_t n,Time first,Time span){
        vector<Frame> frames;
        for(int c=0;c<4;++c)frames.push_back(testFrame(c,n,first+(c==3?span:0),first+span,n*4+c));
        admission.submit({n,frames,false,first+span},monitor,lookup,[&](auto& g){
            out.push_back(g.seq);return SyncAdmission::PublishResult::Published;
        });
    };
    send(7,7*T,0);send(8,8*T,13*ms);
    check(admission.depth()==1&&out==vector<int>{7},"pending external prefix");
    s.trustedPeriodNs=T/2;++s.periodVersion;
    for(int i=9;i<=11;++i)send(i,9*T+(i-9)*T/2,0);
    cout<<"candidate8="<<count(out.begin(),out.end(),8)<<" last="<<(out.empty()?0:out.back())<<" expired="<<s.droppedUnconfirmedTimeoutGroups;
    check(!count(out.begin(),out.end(),8)&&count(out.begin(),out.end(),11)==1&&s.droppedUnconfirmedTimeoutGroups==1,"frequency-only prefix");
}
static void r09(string part){
    if(part.empty()||part=="contracts"){
        test("09.1",binding);test("09.2",crossRound);test("09.3",scope);
    }
    if(part.empty()||part=="version"){
        isolatedJitter();
        test("09.4 external period",frequencyOnly);
        for(bool hz:{true,false})test(hz?"09.4 frequency":"09.4 operation",[&]{version(hz);});
        Trace n,b;check(loadTrace(n,b),"field ZIP");
        for(int phase:{0,5,10,15})test("09.4 field"+key({phase}),[&]{field(n,phase,false);});
    }
    if(part.empty()||part=="links")for(bool fault:{false,true})for(bool segment:{false,true})
        test("09.5 fault/segment"+key({fault,segment}),[&]{links(fault,segment);});
}
#include "v4_2_replay.inc"
#include "v4_3_replay.inc"
static int run(string name,string part){
    cout<<unitbuf;
    if(name=="r11")r11(part);
    else if(name=="r10")r10();
    else if(name=="r09"){
        if(part.empty())part=qEnvironmentVariable("V41_R09_PART").toStdString();
        r09(part);
    }
    else{
        vector<void(*)()> groups{r01,r02,r03,r04,r05,r06,r07,r08};
        groups.at(stoi(name.substr(1))-1)();
    }
    waitFor([]{return scan::finishReports();});
    cout<<name<<" cases="<<cases<<" failed="<<failed<<" V4-errors="<<failures<<"\n";
    return !cases||failed||failures?1:0;
}
} // namespace v41
