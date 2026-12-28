void credibility() {
    using S=ControllerState;
    for (int fault=0;fault<9;++fault) {
        Board b;
        checkThat(!b.ctl.returnMotor());
        b.start(1000+fault,100,1000,fault==0);
        auto s=b.sim->status();
        if (fault==0) b.sim->advance(10000);
        if (fault==1 || fault==2 || fault==3) {
            if (fault==1) {
                s.counts[0]=50;b.sim->setStatus(s);
                until([&]{auto snap=b.ctl.snapshot();return snap.report && snap.report->counts[0]==50;});
            }
            s.counts[0]=fault==1?30:fault==2?UINT32_MAX:101;
            b.sim->setStatus(s);
        }
        if (fault==4 || fault==5) {
            if (fault==4) s.fault=1;
            else ++s.runId;
            b.sim->setStatus(s);
            until([&]{auto state=b.ctl.snapshot().state;return state==S::ConnectedIdle || state==S::Uncertain;});
        } else if(fault==6) {
            b.sim->offline=true;
            b.ctl.stopRun();b.wait(S::Uncertain);
            checkThat(!b.ctl.returnMotor() && b.ctl.resetConfirmed());
        } else if(fault==7) {
            b.finish();
            b.ctl.stopRun(StopIntent::DisconnectAfter);b.wait(S::Disconnected);
            checkThat(b.ctl.connectAsync("SIM"));b.wait(S::ConnectedIdle);
        } else if(fault==8) {
            b.finish();
            checkThat(b.ctl.returnMotor());b.wait(S::Running);
            s=b.sim->status();s.counts[0]=40;s.state=3;s.quiescent=true;b.sim->setStatus(s);
            b.wait(S::ConnectedIdle);
        } else {
            b.ctl.stopRun();b.wait(S::ConnectedIdle);
        }
        std::cout<<"R04 fault="<<fault<<" balance="<<b.ctl.snapshot().remaining<<"\n";
        checkThat(!b.ctl.snapshot().remaining && !b.ctl.returnMotor());
    }
    auto fw=std::make_shared<SimulatedPaf8Firmware>();
    Status takeover;takeover.runId=999;takeover.state=2;takeover.quiescent=false;takeover.counts[0]=34;
    fw->setStatus(takeover);
    FpgaController ctl(fw,5,30000);
    checkThat(ctl.connectAsync("SIM"));
    until([&]{return ctl.snapshot().takeover;});
    ctl.stopRun();until([&]{return ctl.snapshot().state==S::ConnectedIdle;});
    checkThat(!ctl.returnMotor());
    std::cout<<"R04 takeover rejected\n";
}
