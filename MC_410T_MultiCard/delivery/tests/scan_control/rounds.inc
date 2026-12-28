struct Capture {
    QString base;
    AcqConfig cfg;
    FileSaver a{0},b{1};
    DataProcessor da,db;
    HostOutput output;
    SourceCore source;
    int ingress=0;
    std::function<void()> countHook;
    static AcqConfig setup(){AcqConfig v;v.nCards=2;v.acqTimeNs=512;return v;}
    Capture(QString dir,int logical,int k=1,bool disable=false,double timeout=0,int idle=0):
        base(dir),cfg(setup()),da(0,nullptr,nullptr,cfg),db(1,nullptr,nullptr,cfg),
        output(32,50,{&da,&db},{&a,&b},nullptr,nullptr,logical,[this](const auto& e){
            if(e.kind==PhysicalRoundEvent::Kind::CountBoundary && countHook) countHook();
        },timeout,k,disable),
        source({2,128,32,idle},[this](Frame f){output.card(f);},{}) {
        QDir().mkpath(base);
        output.setScanConfig(cfg);
        source.setAssemblySink([this](auto c,auto s,auto i,auto t,auto q){output.assemblyStarted(c,s,i,t,q);});
        source.prepareStart(77);source.completeStart(true,1);output.beginSession(77);output.start();
    }
    void save(QStringList dirs) {
        std::vector<scan::Target> targets;
        for(auto leaf:dirs) {
            auto dir=base+"/"+leaf;
            QDir().mkpath(dir);
            targets.push_back(scan::target(dir,targets.size()+1));
        }
        output.setSaveSessionResolver([](auto,auto gen){return gen+1;});
        scan::Request q;
        q.request=4;q.automatic=5;
        q.resolve=[targets](auto,auto gen){return targets.at(gen);};
        auto gen=output.startSaving(base,1000,"data",[targets](auto g){return targets.at(g-1).dir;},
            {},{},[](auto& e){if(e.eventId)std::cout<<"card="<<e.card+1<<" gen="<<e.round.roundGeneration
              <<" kind="<<int(e.kind)<<" confirmed="<<e.totals.confirmed<<" event="<<e.eventId<<"\n";},{},q);
        until([&]{return output.savingApplied(gen);});
    }
    void send(int seq,Time t,int card=-1) {
        unsigned char data[1028]={0,0,uint8_t(seq),uint8_t(seq>>8)};
        for(int i:{0,1})if(card<0 || i==card) {
            until([&]{return output.cardDepth(i)<300;});
            checkThat(source.ingest(i,data,sizeof(data),t,++ingress)==Decision::Accepted);
        }
    }
    void finish() {
        output.endSession(true);
        auto end=output.stopSaving();
        until([&]{return output.savingApplied(end);});
        output.stop();
        checkThat(!output.stats().saveQueueFull);
    }
    QString path(QString leaf) const {return base+"/"+leaf+"/"+leaf+"_scandata.md";}
    QString text(QString leaf) const {
        QFile f(path(leaf));
        return f.open(QIODevice::ReadOnly)?QString::fromUtf8(f.readAll()):QString();
    }
    void expect(QString leaf,QString fact) {
        until([&]{return text(leaf).contains(fact);});
        std::cout<<"read "<<path(leaf).toStdString()<<" "<<fact.toStdString()<<"\n";
    }
};
struct Board {
    using S=ControllerState;
    std::shared_ptr<SimulatedPaf8Firmware> sim=std::make_shared<SimulatedPaf8Firmware>();
    FpgaController ctl{sim,5,30000};
    Compiled p;
    Board() {sim->minorVersion=8;checkThat(ctl.connectAsync("SIM"));wait(S::ConnectedIdle);}
    void wait(S s){until([&]{return ctl.snapshot().state==s;});}
    Time start(int id,int steps,int hz=1000,bool warm=false) {
        auto c=ControlConfig::makeDefault();
        c.motor={2,unsigned(steps),id!=831};
        c.channels[0]={false,1000,10,100};
        c.channels[7]={false,double(hz),20,100};
        c.switches={true,warm,warm,false,true};
        c.channels[3]={false,500,50,0};c.channels[4]={false,500,20,100};
        c.warmup={warm,2};
        p=Paf8Protocol::compile(c,id);
        checkThat(ctl.startRun(p));wait(S::Running);
        std::cout<<"START id="<<id<<" groups="<<p.groups<<" first="<<p.pulses[7].delay<<"\n";
        return std::atomic_load(&currentScan)->sent;
    }
    void finish(int n=0) {
        if (n) {sim->advance(p.edge(0,n-1)+p.pulses[0].width);checkThat(ctl.stopRun());}
        else sim->advance(p.sequenceEnd+1);
        wait(S::ConnectedIdle);
        std::cout<<"terminal id="<<sim->status().runId<<" STEP="<<sim->status().counts[0]<<" DAQ="<<sim->status().counts[7]<<"\n";
    }
    void back(int n) {
        checkThat(ctl.snapshot().remaining==unsigned(n) && ctl.returnMotor());
        wait(S::Running);sim->advance(500000000);wait(S::ConnectedIdle);
        auto s=sim->status();checkThat(!s.counts[7] && s.counts[0]==unsigned(n));
        std::cout<<"reverse STEP="<<s.counts[0]<<" DAQ="<<s.counts[7]<<"\n";
    }
};
void idleStopBalance() {
    for (int returned:{-1,0,500}) {
        Board b;
        b.start(2302,1300);
        b.finish();
        if (returned>=0) {
            checkThat(b.ctl.returnMotor());
            b.wait(Board::S::Running);
            if (returned) b.sim->advance(b.p.edge(0,returned-1)+b.p.pulses[0].width);
            checkThat(b.ctl.stopRun());
            b.wait(Board::S::ConnectedIdle);
        }
        const unsigned balance=1300-std::max(0,returned);
        for (int n=0;n<2;++n) {
            checkThat(b.ctl.stopRun());
            b.wait(Board::S::ConnectedIdle);
            checkThat(b.ctl.snapshot().remaining==balance);
        }
        b.back(balance);
        checkThat(!b.ctl.snapshot().remaining && !b.ctl.returnMotor());
    }
}
void rounds() {
    idleStopBalance();
    QTemporaryDir root;root.setAutoRemove(false);
    std::cout<<"ROUNDS ROOT "<<root.path().toStdString()<<"\n";
    Board board;
    {
        Capture a(root.filePath("S01"),4000);
        a.save({"001"});
        auto t=board.start(808,8002,1000,true);
        board.sim->advance(25000000);
        checkThat(!board.sim->status().counts[7] && !QFile::exists(a.path("001")));
        a.send(1,t+500000000);
        a.expect("001","控制来源 unknown");
        checkThat(!a.text("001").contains("runId="));
        until([&]{return ScanRun::now()-t>2000200000;});
        a.send(2,t+2000200000);
        board.finish();
        a.finish();
        checkThat(scan::drain());
        a.expect("001","runId=808 DONE");
    }
    for(auto leaf:QStringList{"037","1000"}) {
        Capture a(root.filePath("S02"+leaf),1,0);
        a.save({leaf});
        std::promise<void> boundary,release;
        auto gate=release.get_future().share();
        a.countHook=[&]{boundary.set_value();checkThat(gate.wait_for(10s)==std::future_status::ready);};
        auto producer=std::async(std::launch::async,[&]{a.send(1,1000000,0);});
        checkThat(boundary.get_future().wait_for(5s)==std::future_status::ready);
        a.expect(leaf,"启动参数");
        checkThat(!a.text(leaf).contains("本圈采集已结算") && !a.a.savedCount());
        std::cout<<"Count held before terminal enqueue, saved=0 and no settlement\n";
        release.set_value();producer.get();
        checkThat(!a.text(leaf).contains("最终摘要"));
        a.send(1,1100000,1);
        a.finish();checkThat(scan::drain());
        a.expect(leaf,"可见 1，过滤 0，逻辑 1");
        a.expect(leaf,"正式 A/B 1");
    }
    {
        Capture a(root.filePath("S03"),4000);
        std::vector<std::pair<std::shared_ptr<scan::Record>,RawSaveReceipt>> held;
        scan::intercept=[&](auto r,RawSaveReceipt e){
            if(e.card!=1)return false;
            held.emplace_back(r,e);return true;
        };
        a.save({"001"});
        auto t=board.start(806,8000)+1000000;
        for(int i=1;i<=1299;++i)a.send(i,t+i*1000,i==1299?0:-1);
        board.finish(2599);
        a.expect("001","DAQ_SYNC 1300");
        a.finish();
        scan::intercept={};
        checkThat(held.size()==1 && !a.text("001").contains("最终摘要"));
        board.back(2599);
        auto [r,e]=held.front();
        scan::deliver(r,e);scan::deliver(r,e);
        checkThat(scan::drain());
        a.expect("001","可见 1299，过滤 1，逻辑 1298");
        a.expect("001","正式 A/B 1298");
        a.expect("001","正式 A/B 1297");
        checkThat(a.text("001").count("## 最终摘要")==1);
    }
    {
        Capture a(root.filePath("S16"),4000);
        a.save({"037","038"});
        auto t=board.start(810,8002,2000)+1000000;
        for(int i=1;i<=8002;++i) {
            a.send(i,t+i*1000);
            if(i==4001) {
                a.expect("037","本圈采集已结算");
                checkThat(board.sim->status().state==2 && !board.ctl.returnMotor());
            }
        }
        a.finish();
        a.expect("038","等待运行终值");
        board.finish();
        checkThat(scan::drain());
        for(auto leaf:QStringList{"037","038"}) {
            a.expect(leaf,"可见 4001，过滤 1，逻辑 4000");
            a.expect(leaf,"DAQ_SYNC 8002");
            checkThat(a.text(leaf).count("正式 A/B 4000")==4 && a.text(leaf).count("## 最终摘要")==1);
        }
        board.back(8002);
    }
    for(int contribute:{0,1}) {
        Capture a(root.filePath("S09-"+QString::number(contribute)),8,0,true);
        a.save({"001"});
        auto t=board.start(821,10);
        a.send(1,t+200000);
        board.finish();
        a.output.endSession(false);
        checkThat(!a.text("001").contains("最终摘要"));
        auto u=board.start(822,10);
        if(contribute){a.send(2,u+200000);board.finish();}
        else {board.ctl.stopRun();board.wait(Board::S::ConnectedIdle);}
        a.finish();checkThat(scan::drain());
        a.expect("001","runId=821 DONE");
        checkThat(a.text("001").contains("runId=822")==bool(contribute));
    }
    {
        for (int replace:{0,1}) {
            const auto path=root.filePath("S05-"+QString::number(replace));
            Capture a(path+"/A",8);
            std::vector<std::pair<std::shared_ptr<scan::Record>,RawSaveReceipt>> held;
            scan::intercept=[&](auto r,RawSaveReceipt e){
                if(e.card!=1)return false;
                held.emplace_back(r,e);return true;
            };
            a.save({"001"});
            scan::delayTerminal=830;
            auto t=board.start(830,4000);
            a.send(1,t+200000);a.send(2,t+300000);
            a.expect("001","runId=830");
            board.finish();
            a.finish();
            scan::intercept={};
            checkThat(held.size()==1 && !scan::drain(30));
            board.back(4000);
            Capture b(path+"/B",8);
            b.save({"001"});
            auto u=board.start(831,200,2000);
            b.send(1,u+200000);b.send(2,u+300000);
            b.expect("001","runId=831");
            const auto before=readFile(b.path("001"));
            auto [r,e]=held.front();
            scan::deliver(r,e);
            a.expect("001","等待运行终值");
            if (replace) {
                // The text becomes readable before the journal releases its write handle.
                until([&]{return QFile::rename(a.path("001"),a.path("001")+".old");});
                QFile f(a.path("001"));
                checkThat(f.open(QIODevice::NewOnly|QIODevice::WriteOnly) && f.write("sentinel")==8);
            }
            scan::delayTerminal=0;
            scan::deliver(r,e);
            if (!replace) a.expect("001","runId=830 DONE");
            checkThat(before==readFile(b.path("001")));
            board.finish();b.finish();
            checkThat(scan::drain());
            b.expect("001","runId=831 DONE");
            checkThat(!b.text("001").contains("runId=830"));
            if (replace) checkThat(readFile(a.path("001"))=="sentinel");
            else checkThat(a.text("001").count("## 最终摘要")==1);
            std::cout<<"S05 B unchanged before release sha256="<<scan::hash(before).toStdString()<<" replaced="<<replace<<"\n";
        }
    }
    {
        Capture a(root.filePath("S17"),2,0);
        a.save({"001","002","003","004"});
        auto t=board.start(840,0);
        board.sim->advance(500000);
        checkThat(board.sim->status().state==2);
        a.send(1,t+200000);a.send(2,t+300000);
        a.expect("001","等待运行终值");
        auto end=a.output.stopSaving();until([&]{return a.output.savingApplied(end);});
        a.send(3,t+400000);a.send(4,t+500000);
        a.save({"001","002","003","004"});
        a.send(5,t+600000);a.send(6,t+700000);a.send(7,t+800000);
        a.finish();
        a.expect("003","等待运行终值");a.expect("004","等待运行终值");
        checkThat(!QFile::exists(a.path("002")));
        {
            scan::Handle busy{CreateFileW(a.path("001").toStdWString().c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr)};
            board.ctl.stopRun();board.wait(Board::S::ConnectedIdle);
            a.expect("004","runId=840 STOP IDLE");
            checkThat(scan::drain());
        }
        a.expect("001","runId=840 STOP IDLE");
        a.expect("003","连续，直到停止");
        board.back(20);
    }
    {
        Capture a(root.filePath("S07"),4,1);
        a.save({"001"});a.send(1,1,0);a.finish();
        checkThat(scan::drain());
        a.expect("001","可见 1，过滤 1，逻辑 0");
        checkThat(a.text("001").count("正式 A/B 0")==4);
    }
    {
        Capture a(root.filePath("S07fail"),1,0);
        a.save({"001"});a.a.setWriteFaultForTest(1);
        a.send(1,1);a.finish();checkThat(scan::drain());
        a.expect("001","写入未确认 1");
        a.expect("001","IO故障=1");
    }
    {
        Capture a(root.filePath("S11"),2,0);
        a.save({"001","002"});
        a.send(1,1);
        checkThat(!a.output.stageRoundPolicy({3,1,false,0,7,12,4,4}));
        a.send(2,2);
        for(int i=3;i<=6;++i)a.send(i,i);
        a.finish();checkThat(scan::drain());
        a.expect("001","逻辑目标 2，起始过滤 0");
        a.expect("002","策略 7，总 A-line 12，重叠 4，通道数 4，逻辑目标 3，起始过滤 1");
    }
    {
        Capture a(root.filePath("S15legacy"),8,1,false,0,1000);
        a.save({"001"});a.send(9,1000000);
        a.source.poll(1100000000);
        a.finish();checkThat(scan::drain());
        checkThat(!QFile::exists(a.path("001")) && a.source.counters().startupFilteredCards==2);
        std::cout<<"legacy cleared=2 no MD\n";
    }
    {
        Capture a(root.filePath("S15"),8,1);
        a.save({"001"});
        auto t=board.start(880,10);
        SourceCore s({2,181,32,0},[&](Frame f){a.output.card(f);},{});
        s.setAssemblySink([&](auto c,auto session,auto i,auto first,auto q){a.output.assemblyStarted(c,session,i,first,q);});
        s.prepareStart(77);s.completeStart(true,1);
        auto packet=[&](int c,int idx,int ms) {
            std::vector<uint8_t> p(idx?12:1444);p[0]=idx;p[2]=42;
            s.ingest(c,p.data(),p.size(),t+(ms-100)*1000000LL,ms);
        };
        packet(0,0,99);packet(1,0,101);packet(1,1,102);packet(0,1,103);
        board.finish();a.finish();checkThat(scan::drain());
        a.expect("001","可见 1，过滤 1，逻辑 0");
        checkThat(!a.text("001").contains("runId=880"));
        std::cout<<"99/103 101/102 earliest excludes run 880\n";
    }
    {
        Capture a(root.filePath("S10"),8,0);
        a.send(1,1000000);
        checkThat(!QFile::exists(a.path("001")));
        a.save({"001"});
        board.sim->delayNext(0x22,300);
        auto c=ControlConfig::makeDefault();
        c.switches={true,false,false,false,true};
        c.motor={1,10,true};
        board.p=Paf8Protocol::compile(c,885);
        checkThat(board.ctl.startRun(board.p));
        until([&]{return board.sim->status().runId==885 && board.sim->status().state==2;});
        auto run=std::atomic_load(&currentScan);
        checkThat(!run->ack);
        a.send(2,run->sent+run->plan.pulses[7].delay*20+1000);
        board.wait(Board::S::Running);
        board.finish();a.finish();checkThat(scan::drain());
        a.expect("001","runId=885 DONE");
        a.expect("001","部分覆盖 起点 1");
    }
    {
        Capture a(root.filePath("S08"),2,0);
        auto gen=a.output.startSaving(a.base,1,"manual");
        until([&]{return a.output.savingApplied(gen);});
        for(int i=1;i<=4;++i)a.send(i,i);
        a.save({"001","002","003"});
        a.send(5,5);a.send(6,6);a.finish();checkThat(scan::drain());
        auto body=readFile(a.base+"/S08_scandata.md");
        checkThat(body.count("## 最终摘要")==2 && body.contains("Card1_ChA_manual_003.dat"));
        a.expect("003","正式 A/B 2");
    }
    {
        Capture a(root.filePath("S11resume"),8,0);
        auto gen=a.output.startSaving(a.base,100,"recover");
        until([&]{return a.output.savingApplied(gen);});
        a.send(1,1);
        a.output.prepareConfigurationRestart();
        a.output.stop();
        auto cfg=Capture::setup();
        DataProcessor da(0,nullptr,nullptr,cfg),db(1,nullptr,nullptr,cfg);
        HostOutput out(32,50,{&da,&db},{&a.a,&a.b},nullptr,nullptr,8,{},0,0,false);
        out.setScanConfig(cfg);out.beginSession(78);out.start();
        scan::Request q;q.dir=a.base;q.suffix="recover";q.count=100;
        gen=out.resumeSaving({},{},{},q);
        until([&]{return out.savingApplied(gen);});
        SourceCore src({2,128,32,0},[&](Frame f){out.card(f);},{});
        src.prepareStart(78);src.completeStart(true,1);
        unsigned char data[1028]={0,0,2};
        for(int c:{0,1})src.ingest(c,data,sizeof data,100,c+1);
        out.stop();checkThat(scan::drain());
        auto body=readFile(a.base+"/S11resume_scandata.md");
        checkThat(body.count("## 最终摘要")==2 && body.count("正式 A/B 1，")==8);
        std::cout<<"S11 restored request, two sections each 1/1\n";
    }
    {
        Capture a(root.filePath("F05"),2,0);
        a.save({"001"});
        scan::holdWriter=true;
        a.send(1,1);a.send(2,2);a.finish();
        checkThat(!scan::drain(20) && !scan::finishReports());
        scan::noteTimeout();
        QDir evidence(QDir::tempPath()+"/diagnostics");
        const auto files=evidence.entryList({"*.unsettled"},QDir::Files);
        checkThat(files.size()==1);
        auto snapshot=QJsonDocument::fromJson(readFile(evidence.filePath(files.first()))).object();
        auto events=snapshot["unconfirmed"].toArray();
        checkThat(events.size()==4 && snapshot["submitted"].toInt()-snapshot["consumed"].toInt()==4);
        for (auto source:QStringList{"source","card1","card2"}) {
            auto fence=snapshot["producers"].toObject()[source].toObject();
            checkThat(fence["submitted"].toInt()-fence["consumed"].toInt()==(source=="source"?2:1));
        }
        for (auto event:events) checkThat(event.toObject()["directory"].toString()==a.base+"/001");
        std::cout<<"F05 source stopped; deadline expired; retaining frozen facts\n";
        scan::holdWriter=false;
        checkThat(scan::drain());
        a.expect("001","## 最终摘要");
    }
    {
        Capture a(root.filePath("S18"),2,0);
        a.save({"001","002"});
        a.send(65535,1,0);a.send(0,2,0);a.send(65535,3,1);a.send(1,4,0);
        checkThat(a.output.normalizerSnapshot().physicalDistinctObserved==3);
        a.finish();checkThat(scan::drain());
        a.expect("001","可见 2，过滤 0，逻辑 2");a.expect("002","可见 1，过滤 0，逻辑 1");
    }
    {
        Capture a(root.filePath("S18timeout"),8,2,false,1);
        a.save({"001","002"});a.send(41,1000000000);
        checkThat(!a.output.pollPhysicalRoundTimeout(1999999999));
        a.send(42,2000000000);a.finish();checkThat(scan::drain());
        a.expect("001","Timeout，可见 1，过滤 1，逻辑 0");a.expect("002","可见 1，过滤 1，逻辑 0");
    }
}
