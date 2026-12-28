static void scanReturn() {
    using namespace paf8;
    using State=ControllerState;
    auto fw=MainWindow::testFirmware=std::make_shared<SimulatedPaf8Firmware>();
    fw->minorVersion=8;
    MainWindow w;
    checkWindowTitle(w);
    std::cout<<std::unitbuf<<"title="<<w.windowTitle().toStdString()<<"\n";
    auto& panel=*w.m_fpga;
    auto& ctl=panel.bridge.controller;
    auto wait=[&](State state) {
        waitFor([&]{panel.refresh();return ctl.snapshot().state==state;},"motion transition");
        panel.refresh();
        auto v=ctl.snapshot();
        if (v.returnPreflight) {
            auto& raw=v.returnPreflightRaw;
            std::cout<<"STATUS RX "<<QByteArray(reinterpret_cast<const char*>(raw.data()),raw.size()).toHex().toStdString()
                     <<" id="<<v.returnPreflight->runId<<" steps="<<v.returnPreflight->counts[0]
                     <<" state="<<int(v.returnPreflight->state)<<" quiet="<<v.returnPreflight->quiescent<<"\n";
        }
        std::cout<<"op="<<v.opGen<<" connection="<<v.connectionGen<<" state="<<int(v.state)
                 <<" run="<<v.activeRunId<<" balance="<<v.remaining<<" "<<v.message<<"\n";
    };
    auto dump=[&](size_t from,bool blocked=false) {
        auto frames=fw->frames();
        int starts=0;
        for (auto i=from;i<frames.size();++i) {
            auto& b=frames[i];
            std::cout<<"TX "<<QByteArray(reinterpret_cast<const char*>(b.data()),b.size()).toHex().toStdString()<<"\n";
            if (blocked) check(b[1]!=0x21 && b[1]!=0x26 && b[1]!=0x25 && b[1]!=0x22,"forbidden motion");
            if (b[1]==0x22) ++starts;
        }
        return starts;
    };
    check(ctl.connectAsync("SIM"),"connect SIM");
    wait(State::ConnectedIdle);
    auto c=ControlConfig::makeDefault();
    c.motor={2,4,true};
    c.switches={true,true,true,false,true};
    c.channels[0]={false,1000,10,100};
    c.channels[7]={true,1000,20,100};
    c.channels[3]={false,1000,50,0};
    c.channels[4]={true,1000,20,100};
    auto ordinary=[&](unsigned id,unsigned steps) {
        c.motor.totalSteps=steps;
        const auto p=Paf8Protocol::compile(c,id);
        auto mark=fw->frames().size();
        check(ctl.startRun(p),"ordinary");
        wait(State::Running);
        check(dump(mark)==1,"ordinary start count");
        fw->advance(p.sequenceEnd+1);
        wait(State::ConnectedIdle);
        check(ctl.snapshot().remaining==steps && panel.returnMotor_->isEnabled(),"ordinary balance");
    };
    auto form=static_cast<QFormLayout*>(panel.motor->layout());
    int dir,btn;
    QFormLayout::ItemRole role;
    form->getWidgetPosition(panel.motor->direction,&dir,&role);
    auto *row=widget<QWidget>(panel,"returnRow");
    form->getWidgetPosition(row,&btn,&role);
    check(row->layout()->spacing()==6 && row->layout()->contentsMargins()==QMargins() &&
          row->layout()->itemAt(0)->widget()==panel.autoReturn_ &&
          row->layout()->itemAt(1)->widget()==panel.returnMotor_ && !panel.autoReturn_->isChecked(),
          "manual and auto return layout/default");
    std::cout<<"direction row="<<dir<<" returnMotor row="<<btn<<" spanning="<<(role==QFormLayout::SpanningRole)<<"\n";
    check(btn==dir+1 && role==QFormLayout::SpanningRole,"return placement");
    for (auto [id,n]:std::vector<std::pair<unsigned,unsigned>>{{0,0},{812,4},{811,0},{811,3}}) {
        ordinary(811,4);
        Status fake;
        fake.runId=id;
        fake.counts[0]=n;
        fw->setStatus(fake);
        auto mark=fw->frames().size();
        std::cout<<"G1 expected=811/4 inject="<<id<<"/"<<n<<"\n";
        panel.returnMotor_->click();
        wait(State::ConnectedIdle);
        check(fw->frames().size()>mark && !dump(mark,true) && !ctl.snapshot().remaining,"G1");
    }
    ordinary(812,1300);
    panel.table->fields[0][0]->setText("713");
    panel.table->fields[1][0]->setText("713");
    auto back=[&](unsigned id,unsigned target,unsigned stop,bool done) {
        auto mark=fw->frames().size();
        auto b=c;
        b.switches={true,false,false,false,false};
        b.motor={2,target,!c.motor.clockwise};
        auto p=Paf8Protocol::compile(b,id);
        p.config[2]=Paf8Protocol::compile(c,1).config[2];
        auto prior=fw->status();
        std::cout<<"return preflight "<<prior.runId<<"/"<<prior.counts[0]<<" target="<<target<<"\n";
        auto editor=panel.motor->read();
        const auto motorFrequency=panel.table->fields[1][0]->text();
        const auto saved=panel.table->isEnabled();
        panel.returnMotor_->click();
        panel.returnMotor_->click();
        check(!ctl.returnMotor() && !ctl.startRun(p),"busy");
        wait(State::Running);
        auto frames=fw->frames();
        check(dump(mark)==1 && std::find(frames.begin()+mark,frames.end(),Paf8Protocol::frame(0x21,p.config))!=frames.end(),"wire plan");
        fw->advance(done?p.sequenceEnd+1:stop?p.edge(0,stop-1)+p.pulses[0].width:p.edge(0,0)-1);
        if (!done) panel.stop->click();
        wait(State::ConnectedIdle);
        auto s=fw->status();
        std::cout<<"actual="<<s.runId<<"/"<<s.counts[0]<<" mask="<<int(p.config[0])<<" low="<<int(p.config[2])<<"\n";
        check(s.runId==id && s.counts[0]==stop && ctl.snapshot().remaining==target-stop,"return count");
        for (int i:{3,4,5,6,7}) {
            check(!s.counts[i],"nonmotor pulse");
            auto low=(p.config[2]>>i)&1;
            for(auto stage:{"CONFIG","ARMED","START","RUN","STOP/DONE"})
                std::cout<<stage<<" lane="<<i<<" enable=0 asserted=0 physical="<<low<<"\n";
        }
        check(panel.table->fields[1][0]->text()==motorFrequency,"edited rate changed");
        std::cout<<"retained UI frequency="<<motorFrequency.toStdString()<<" original Hz="<<c.channels[0].frequencyHz<<"\n";
        check(panel.motor->read().clockwise==editor.clockwise && panel.motor->read().totalSteps==editor.totalSteps &&
              panel.table->isEnabled()==saved,"return must not change editor");
    };
    back(813,1300,500,false);
    back(814,800,800,true);
    check(!ctl.returnMotor(),"no repeat");
    ordinary(901,1300);
    back(902,1300,0,false);
    back(903,1300,100,false);
    back(904,1200,300,false);
    back(905,900,900,true);
    ordinary(911,4);
    fw->rejectNext(0x22,1);
    panel.returnMotor_->click();
    wait(State::ConnectedIdle);
    check(!ctl.snapshot().remaining,"unconfirmed start");
    c.motor.totalSteps=8000;
    auto p=Paf8Protocol::compile(c,920);
    check(ctl.startRun(p),"nonintegral");
    wait(State::Running);
    fw->advance(p.edge(0,2598)+500);
    panel.stop->click();
    wait(State::ConnectedIdle);
    check(fw->status().counts[7]==1300 && ctl.snapshot().remaining==2599,"2599/1300");
    back(921,2599,2599,true);
    ordinary(928,4000);
    back(929,4000,4000,true);
    c.switches={true,false,false,false,false};
    c.motor.clockwise=false;
    ordinary(930,4000);
    back(931,4000,4000,true);
    c.motor.totalSteps=4000;
    auto ccw=Paf8Protocol::compile(c,932);
    check(ctl.startRun(ccw),"CCW ordinary");
    wait(State::Running);
    fw->advance(ccw.edge(0,1299)+ccw.pulses[0].width);
    panel.stop->click();wait(State::ConnectedIdle);
    back(933,1300,1300,true);
    ordinary(935,4);
    auto mark=fw->frames().size();
    fw->shortenNext(0x24);
    panel.returnMotor_->click();wait(State::ConnectedIdle);
    dump(mark,true);
    check(!ctl.snapshot().remaining,"no return after malformed preflight");
    ordinary(936,4);
    mark=fw->frames().size();
    fw->delayNext(0x21,500);
    panel.returnMotor_->click();
    waitFor([&]{return fw->status().runId==937;},"CONFIG armed");
    panel.stop->click();wait(State::ConnectedIdle);
    check(!dump(mark) && fw->status().runId==937 && fw->status().counts[0]==4 &&
          !ctl.snapshot().remaining,"CONFIG plus stale steps");
    ordinary(938,4);
    mark=fw->frames().size();
    fw->delayNext(0x25,500);
    panel.returnMotor_->click();
    waitFor([&]{return fw->frames().back()[1]==0x25;},"motion received");
    auto wrong=fw->status();wrong.runId=33;fw->setStatus(wrong);
    wait(State::ConnectedIdle);
    check(!dump(mark) && !ctl.snapshot().remaining,"wrong ARMED id");
    ordinary(950,4);
    back(951,4,4,false);
    c.switches.daq=true;
    auto plan=Paf8Protocol::compile(c,955);
    check(ctl.startRun(plan),"unavailable DAQ");wait(State::Running);
    auto unknown=fw->status();unknown.counts[0]=3;unknown.counts[7]=UINT32_MAX;
    fw->setStatus(unknown);panel.stop->click();wait(State::ConnectedIdle);
    check(ctl.snapshot().remaining==3,"DAQ validity independent");
    back(956,3,3,true);
    for (auto why:{StopIntent::KeepConnected,StopIntent::DisconnectAfter,StopIntent::CloseAppAfter}) {
        if (ctl.snapshot().state==State::Disconnected) {
            check(ctl.connectAsync("SIM"),"reopen");
            wait(State::ConnectedIdle);
        }
        ordinary(940,4);
        auto mark=fw->frames().size();
        fw->delayNext(0x24,500);
        panel.returnMotor_->click();
        waitFor([&]{return fw->frames().size()>mark;},"delayed status");
        ctl.stopRun(why);
        wait(why==StopIntent::KeepConnected?State::ConnectedIdle:State::Disconnected);
        dump(mark,true);
        check(!ctl.snapshot().remaining,"cancelled preflight");
    }
    scanAutomaticReturn();
    std::cout<<"PASS scan-return\n";
}

// Exercise the production MainWindow receiver, controller worker and wire simulator together.
// No monitor thread or extra STATUS calls: each decision is driven by a round event or pollFpga.
static void scanAutomaticReturn() {
    using namespace paf8;
    using State=ControllerState;
    using Event=paimage::PhysicalRoundEvent;
    using Kind=Event::Kind;
    auto fw=MainWindow::testFirmware=std::make_shared<SimulatedPaf8Firmware>();
    fw->minorVersion=8;
    MainWindow w;
    w.m_netController=new NetworkController(&w);
    w.m_directionMode=1;
    auto &panel=*w.m_fpga;
    auto &ctl=panel.bridge.controller;
    auto poll=[&]{panel.refresh();w.pollFpga();};
    auto wait=[&](State state) {
        waitFor([&]{poll();return ctl.snapshot().state==state;},"auto return state");
        poll();
    };
    check(ctl.connectAsync("COM7"),"auto SIM");
    wait(State::ConnectedIdle);
    panel.autoReturn_->click();
    check(panel.autoReturn_->isChecked(),"auto switch");
    auto c=ControlConfig::makeDefault();
    c.motor={2,12,true};
    c.channels[0]={true,1000,10,100};
    c.channels[7]={true,1000,20,100};
    c.channels[3]={false,1000,50,0};
    c.channels[4]={true,1000,20,100};
    Compiled plan;
    size_t mark=0;
    unsigned session=1000;
    auto count=[&](int cmd) {
        const auto frames=fw->frames();
        return std::count_if(frames.begin()+mark,frames.end(),[&](auto &b){return b.at(1)==cmd;});
    };
    auto begin=[&](unsigned steps,bool motorOnly=false,bool warm=false,bool waitAck=true) {
        ++session;
        MainWindow::testSample={{session,0}};
        c.motor.totalSteps=steps;
        c.switches={true,!motorOnly,!motorOnly,false,!motorOnly};
        c.warmup={warm,5};
        plan=Paf8Protocol::compile(c,session*10);
        panel.log->clear();
        check(ctl.startRun(plan),"submit ordinary plan");
        panel.submitted(plan,c,true);
        if (waitAck) wait(State::Running);
        mark=fw->frames().size();
    };
    auto queue=[&](const Event &e){w.queueAutoReturnEvent(w.m_netController,e);};
    auto event=[&](Kind kind) {
        Event e;
        e.kind=kind;
        e.measurementSession=session;
        e.roundGeneration=kind==Kind::RoundStarted?0:1;
        queue(e);
    };
    auto flush=[&] {
        QCoreApplication::sendPostedEvents(&w,QEvent::MetaCall);
        poll();
    };
    auto bind=[&]{event(Kind::RoundStarted);flush();};
    auto terminal=[&] {
        fw->advance(plan.sequenceEnd+1);
        wait(State::ConnectedIdle);
        check(w.m_fpgaRun.ended && w.m_fpgaRun.finalCounts,"ordinary DONE before boundary");
    };
    auto reverse=[&](unsigned target,int stops,bool partial=false) {
        const auto geometry=w.m_geometry;
        const auto form=panel.motor->read();
        waitFor([&] {
            poll();
            const auto s=ctl.snapshot();
            return s.state==State::Running && s.returning;
        },"automatic reverse START");
        const auto log=panel.log->toPlainText();
        check(log.count("自动复位已提交")==1 && log.count("自动复位已启动")==1 &&
              log.indexOf("自动复位已提交")<log.indexOf("自动复位已启动"),"submission and START ACK log");
        check(w.m_fpgaRun.ended && w.m_fpgaRun.finalCounts && w.m_fpgaRun.id==plan.runId,
              "original observation settled before return");
        auto expected=c;
        expected.switches={true,false,false,false,false};
        expected.warmup.enabled=false;
        expected.motor={c.motor.stepsPerCycle,target,!c.motor.clockwise};
        auto back=Paf8Protocol::compile(expected,plan.runId+1);
        back.config[2]=plan.config[2];
        const auto frames=fw->frames();
        auto has=[&](int cmd,const Bytes &b){
            return std::find(frames.begin()+mark,frames.end(),Paf8Protocol::frame(cmd,b))!=frames.end();
        };
        check(count(0x23)==stops && count(0x22)==1 && back.config[0]==1 && has(0x21,back.config) &&
              has(0x26,back.aux) && has(0x25,back.motion) && has(0x22,back.start),
              "automatic reverse identical to motor-only manual plan");
        fw->advance(partial?back.edge(0,1)+back.pulses[0].width:back.sequenceEnd+1);
        if (partial) panel.stop->click();
        wait(State::ConnectedIdle);
        auto actual=fw->status();
        check(actual.counts[0]==(partial?2:target) && ctl.snapshot().remaining==(partial?target-2:0) &&
              ctl.snapshot().returnHasDaq==partial,"automatic return balance");
        for (int g:{3,4,5,6,7}) check(!actual.counts[g] && fw->edges(g).empty(),"motor-only reverse");
        check(form.clockwise==panel.motor->read().clockwise && form.totalSteps==panel.motor->read().totalSteps &&
              form.stepsPerCycle==panel.motor->read().stepsPerCycle && geometry==w.m_geometry,
              "automatic return preserves form and imaging direction");
        check(count(0x22)==1,"single reverse");
    };
    for (bool doneFirst:{true,false}) {
        QTemporaryDir root;
        const auto dir=root.filePath("001");
        check(root.isValid() && QDir().mkpath(dir),"A1 raw sandbox");
        AcqConfig cfg;
        cfg.nCards=1;
        cfg.acqTimeNs=512;
        FileSaver saver(0);
        DataProcessor processor(0,nullptr,nullptr,cfg);
        paimage::HostOutput output(32,50,{&processor},{&saver},nullptr,nullptr,4000,queue,2.,0,true);
        output.setScanConfig(cfg);
        output.setRingImagingTriggerLimit(4000);
        paimage::SourceCore source({1,128,32,0},[&](paimage::Frame f){output.card(f);},{});
        source.setAssemblySink([&](auto card,auto sid,auto ingress,auto time,auto trigger){
            output.assemblyStarted(card,sid,ingress,time,trigger);
        });
        begin(8800);
        source.prepareStart(session);
        source.completeStart(true,1);
        output.beginSession(session);
        output.start();
        auto g=output.startSaving(dir,1000,"data");
        waitFor([&]{return output.savingApplied(g);},"A1 save active");
        const auto t=ScanRun::now()+1000000;
        for (int i=1;i<=4400;++i) {
            unsigned char packet[1028]={0,0,uint8_t(i),uint8_t(i>>8)};
            waitFor([&]{return output.cardDepth(0)<256;},"A1 writer drain");
            check(source.ingest(0,packet,sizeof packet,t+i*1000,i)==paimage::Decision::Accepted,"A1 source ingest");
            if (i==1 || i==4000 || i==4400) {
                MainWindow::testSample={{session,i}};
                flush();
                check(!count(0x23) && !count(0x22) && output.normalizerSnapshot().logicalDistinctAccepted==unsigned(i),
                      "A1 imaging limit cannot end acquisition");
            }
        }
        if (doneFirst) terminal();
        check(output.pollPhysicalRoundTimeout(t+2100000000),"A1 real timeout edge");
        flush();
        if (!doneFirst) {
            pump(100);
            check(ctl.snapshot().state==State::Running && !count(0x23) && !count(0x22),"A1 wait for DONE");
            fw->advance(plan.sequenceEnd+1);
        }
        const auto snap=output.normalizerSnapshot();
        check(snap.timeoutBoundaryResets==1 && !snap.countBoundaryResets,"A1 timeout only");
        reverse(8800,0);
        output.endSession();
        g=output.stopSaving();
        waitFor([&]{return output.savingApplied(g);},"A1 save closed");
        output.stop();
        check(!output.stats().saveQueueFull && saver.savedCount()==4400 && paimage::scan::drain(),"A1 confirmed A/B");
        QFile report(dir+"/001_scandata.md");
        check(report.open(QIODevice::ReadOnly),"A1 scan report");
        const auto body=QString::fromUtf8(report.readAll());
        check(body.contains("正式 A/B 4400") && body.contains(QString("runId=%1 DONE").arg(plan.runId)) &&
              body.count("## 普通运行")==1 && body.count("## 最终摘要")==1 &&
              !body.contains(QString("runId=%1").arg(plan.runId+1)),"A1 return excluded from original report");
        std::cout<<"A1 PASS doneFirst="<<doneFirst<<" A/B="<<saver.savedCount()<<" count=0 timeout=1 STOP=0 reverse=8800\n";
    }

    // Keep an earlier STATUS in flight across the last DAQ edge. Its old counts and
    // an unrelated BUZZER_MODE revision must not truncate the final STEP.
    begin(4);
    bind();
    fw->advance(plan.edge(0,0)+plan.pulses[0].width);
    fw->delayNext(0x24,170);
    const auto prior=count(0x24);
    waitFor([&]{return count(0x24)>prior;},"in-flight STATUS");
    const auto rev=ctl.snapshot().buzzerRevision;
    fw->advance(plan.edge(0,2)-plan.edge(0,0));
    check(fw->status().counts[0]==3 && fw->status().counts[7]==2,"A2 final DAQ, one pending STEP");
    event(Kind::CountBoundary);
    flush();
    ctl.setBuzzerAlertOnly(true);
    waitFor([&]{
        poll();
        auto s=ctl.snapshot();
        return s.buzzerRevision>rev && s.report && s.report->counts[7]==2;
    },"A2 wait for fresh last-cycle report");
    check(!count(0x23) && !count(0x22),"A2 no last-cycle stop");
    fw->advance(plan.sequenceEnd);
    reverse(4,0);
    begin(12);
    bind();
    auto third=plan.edge(0,2)+plan.pulses[0].width;
    fw->advance(third);
    check(fw->status().counts[0]==3,"A2 physical count at boundary");
    event(Kind::CountBoundary);
    // The board continues while the event crosses the queued connection.
    fw->advance(plan.edge(0,4)+plan.pulses[0].width-third);
    event(Kind::CountBoundary);
    flush();
    reverse(5,1);
    for(auto kind:{Kind::CountBoundary,Kind::TimeoutBoundary}) {
        begin(0);
        bind();
        fw->advance(plan.edge(0,4)+plan.pulses[0].width);
        event(kind);
        flush();
        reverse(5,1);
    }
    std::cout<<"A2 PASS stale STATUS, last DAQ, later DAQ 3->5 and continuous count/timeout\n";

    begin(21);
    paimage::PhysicalRoundNormalizer filtered(10,queue);
    filtered.setStartupFilterTriggerCount(3);
    filtered.setTimeoutResetSec(2);
    filtered.beginSession(session);
    filtered.classify(session,1,1000000);
    flush();
    check(filtered.timeoutBoundaryIfIdle(2001000000) && !filtered.snapshot().logicalDistinctAccepted &&
          filtered.snapshot().operationalControlFiltered==1,"A3 startup-only timeout");
    flush();
    fw->advance(plan.sequenceEnd+1);
    reverse(21,0);
    begin(0);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    wait(State::ConnectedIdle);
    check(count(0x23)==1 && !count(0x22) && !ctl.snapshot().remaining,"A3 zero steps");
    begin(8,true);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    terminal();
    check(!count(0x22) && !count(0x23) && !ctl.snapshot().returnHasDaq && panel.returnMotor_->isEnabled() &&
          panel.returnMotor_->toolTip().contains("纯电机") && panel.autoReturn_->toolTip().contains("纯电机"),
          "A3 pure motor manual only");
    std::cout<<"A3 PASS startup-only 21 STEP, zero STEP and motor-only manual\n";

    // A real wire START without its ACK may bind this round, but must not yet stop.
    fw->delayNext(0x22,200);
    begin(0,false,false,false);
    waitFor([&]{return fw->status().state==2;},"A4 ordinary START sent");
    mark=fw->frames().size();
    fw->advance(plan.edge(0,2)+plan.pulses[0].width);
    bind();
    event(Kind::CountBoundary);
    flush();
    check(ctl.snapshot().state==State::Starting && !count(0x23),"A4 pending ordinary ACK");
    reverse(3,1);

    begin(8);
    bind();
    terminal();
    fw->delayNext(0x22,250);
    event(Kind::TimeoutBoundary);
    event(Kind::TimeoutBoundary);
    flush();
    waitFor([&]{return count(0x22)==1;},"A4 reverse START on wire");
    check(panel.log->toPlainText().contains("自动复位已提交") && !panel.log->toPlainText().contains("自动复位已启动"),
          "A4 no optimistic ACK");
    reverse(8,0,true);
    check(panel.autoReturn_->isEnabled() && !panel.returnMotor_->isEnabled(),"A4 partial auto/manual exclusion");
    panel.autoReturn_->click();
    check(panel.returnMotor_->isEnabled(),"A4 release manual resume");
    panel.returnMotor_->click();
    wait(State::Running);
    fw->advance(plan.sequenceEnd+1);
    wait(State::ConnectedIdle);
    check(fw->status().counts[0]==6 && !ctl.snapshot().remaining && count(0x22)==2,"A4 manual balance");
    panel.autoReturn_->click();

    begin(8);
    bind();
    terminal();
    auto invalid=fw->status();
    --invalid.counts[0];
    fw->setStatus(invalid);
    event(Kind::TimeoutBoundary);
    flush();
    wait(State::ConnectedIdle);
    check(!count(0x22) && panel.log->toPlainText().contains("自动复位已提交") &&
          panel.log->toPlainText().contains("失败") && !panel.log->toPlainText().contains("自动复位已启动"),
          "A4 preflight blocks reverse");

    begin(8);
    bind();
    fw->advance(plan.edge(0,2)+plan.pulses[0].width);
    panel.stop->click();
    wait(State::ConnectedIdle);
    event(Kind::TimeoutBoundary);
    flush();
    check(!count(0x22) && ctl.snapshot().remaining==3,"A4 late timeout after operator stop");

    begin(0);
    bind();
    fw->advance(plan.edge(0,2)+plan.pulses[0].width);
    fw->delayNext(0x23,200);
    event(Kind::CountBoundary);
    flush();
    check(ctl.snapshot().state==State::Stopping && panel.stop->isEnabled(),"A4 pending automatic STOP cancellable");
    panel.stop->click();
    wait(State::ConnectedIdle);
    check(count(0x23)==1 && !count(0x22),"A4 operator cancelled STOP continuation");

    begin(0);
    bind();
    fw->advance(plan.edge(0,2)+plan.pulses[0].width);
    fw->delayNext(0x23,200);
    event(Kind::CountBoundary);
    flush();
    check(ctl.snapshot().state==State::Stopping && panel.cancelPendingStop && panel.stop->isEnabled(),
          "A4 pending automatic STOP armed before Uncertain");
    fw->offline=true;
    {
        QElapsedTimer waitUncertain;
        waitUncertain.start();
        while (ctl.snapshot().state!=State::Uncertain && waitUncertain.elapsed()<5000)
            QThread::msleep(5);
    }
    check(ctl.snapshot().state==State::Uncertain && panel.cancelPendingStop && panel.stop->isEnabled(),
          "A4 Uncertain reached before pollFpga cleared cancelPendingStop");
    fw->offline=false;
    const auto stopBefore=count(0x23);
    panel.stop->click();
    wait(State::Disconnected);
    check(count(0x23)==stopBefore+1 && !count(0x22) && !panel.cancelPendingStop &&
          ctl.snapshot().message.find("STOP 已确认 IDLE")!=std::string::npos,
          "A4 single stop click recovers Uncertain without automatic reverse");
    check(ctl.connectAsync("COM7"),"A4 reconnect after Uncertain recovery");
    wait(State::ConnectedIdle);
    std::cout<<"A4 PASS Uncertain recovery on single stop click while cancelPendingStop armed\n";

    for(bool pending:{false,true}) {
        begin(8);
        bind();
        event(Kind::TimeoutBoundary);
        if (pending) flush();
        panel.autoReturn_->click();
        panel.autoReturn_->click();
        flush();
        terminal();
        check(!count(0x22) && ctl.snapshot().remaining==8,"A4 toggle invalidates queued and pending boundaries");
    }
    begin(8);
    bind();
    terminal();
    event(Kind::TimeoutBoundary);
    panel.start->click(); // the previous boundary is still queued
    wait(State::Running);
    flush();
    check(!ctl.snapshot().returning && count(0x22)==1 && w.m_fpgaRun.id!=plan.runId,
          "A4 new ordinary START discards old event");
    panel.stop->click();
    wait(State::ConnectedIdle);

    begin(8);
    bind();
    Event wrong;
    wrong.kind=Kind::TimeoutBoundary;
    wrong.measurementSession=session;
    wrong.roundGeneration=2;
    queue(wrong);
    wrong.roundGeneration=1;
    NetworkController other;
    w.queueAutoReturnEvent(&other,wrong);
    --wrong.measurementSession;
    queue(wrong);
    flush();
    terminal();
    check(!count(0x22) && !count(0x23),"A4 session, generation and source fence");

    begin(8,false,true);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    auto early=fw->status();
    early.counts[4]=1;
    fw->setStatus(early);
    wait(State::ConnectedIdle);
    check(count(0x23)==1 && !count(0x22) && !ctl.snapshot().remaining &&
          panel.log->toPlainText().contains("预热期"),"W3 early Q protective STOP cannot reverse");
    std::cout<<"W3 PASS early Q protective STOP without automatic reverse\n";

    begin(8);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    w.m_isMeasuring=true;
    w.onStartMeasureClicked();
    w.m_isMeasuring=false;
    terminal();
    check(!count(0x22),"A4 stop measurement");
    begin(8);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    panel.link->click();
    wait(State::Disconnected);
    check(!count(0x22),"A4 disconnect");
    check(ctl.connectAsync("COM7"),"A4 reconnect");
    wait(State::ConnectedIdle);
    begin(8);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    w.m_isListening=true;
    w.onStartListenClicked();
    terminal();
    check(!count(0x22),"A4 stop listening");
    waitFor([&]{return !w.m_netController;},"A4 listener stopped");
    w.m_netController=new NetworkController(&w);
    begin(8);
    bind();
    event(Kind::TimeoutBoundary);
    flush();
    w.close();
    waitFor([&]{return w.m_closeReady;},"A4 async close");
    check(!count(0x22),"A4 window close");
    MainWindow::testSample.reset();
    std::cout<<"A4 PASS duplicate, ACK, preflight, manual resume, toggle, STOP, new START, measurement, link, listener and close\n";
}
