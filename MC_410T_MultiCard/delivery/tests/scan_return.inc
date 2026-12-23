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
    form->getWidgetPosition(panel.returnMotor_,&btn,&role);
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
    std::cout<<"PASS scan-return\n";
}
