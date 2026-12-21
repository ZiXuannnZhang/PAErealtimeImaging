    static void mouse(QWidget *button) {
        check(button->isEnabled() && button->isVisible() && !QApplication::activeModalWidget(),"mouse target unavailable");
        const QPoint center = button->rect().center();
        check(button->visibleRegion().contains(center),"stop outside viewport");
        for (auto type : {QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent e(type,center,button->mapToGlobal(center),Qt::LeftButton,
                          type==QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(button,&e);
        }
    }

    static void fpgaIntegration() {
        using S = paf8::ControllerState;
        const int font=QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");
        check(font>=0,"offscreen Chinese font");
        QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyhbd.ttc");
        qApp->setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(),10));
        const auto dir = QCoreApplication::applicationDirPath();
        check(dir.endsWith("startup-isolated"),"isolated FPGA tests only");
        QTemporaryDir temp;
        check(temp.isValid(),"seed sandbox");
        qputenv("LOCALAPPDATA",temp.path().toLocal8Bit());
        const auto config = dir+"/fpga_control_config.json";
        const auto motorFile = dir+"/motor_scan_params.json";
        auto clear = [&] {
            QFile::remove(config);
            QFile::remove(motorFile);
            QSettings prefs(paimageSettingsPath(),QSettings::IniFormat);
            prefs.clear();
            prefs.sync();
        };
        auto write = [](QString path,QByteArray data) {
            QFile file(path);
            check(file.open(QIODevice::WriteOnly) && file.write(data)==data.size(),"test file write");
        };
        auto read = [](QString path) {
            QFile file(path);
            check(file.open(QIODevice::ReadOnly),"test file read");
            return file.readAll();
        };
        auto fw = MainWindow::testFirmware = std::make_shared<paf8::SimulatedPaf8Firmware>();
        clear();
        write(config,"{broken");
        rawSessionReplay({"--controls","1","--fpga-faults"});
        clear();
        {
            MainWindow w;
            auto &p=*w.m_fpga;
            auto state=[&]{return p.bridge.controller.snapshot().state;};
            auto wait=[&](S target){
                waitFor([&]{p.refresh(); return state()==target;}, "controller state transition");
                p.refresh();
                w.pollFpga();
            };
            fw->busy=true;
            p.link->click();
            wait(S::Disconnected);
            fw->busy=false;
            p.link->click(); wait(S::ConnectedIdle);
            p.motorOn->setChecked(false);
            p.start->click();
            check(state()==S::ConnectedIdle && !w.m_fpgaRun.id,"v6.7 no motor rejection");
            p.motorOn->setChecked(true);
            fw->rejectNext(0x22,1);
            p.start->click(); wait(S::ConnectedIdle);
            check(!w.m_fpgaRun.confirmed && !w.m_ringConfigDialog->motorLinked(),"START reject rollback");
            std::cout<<"V1 PASS raw command/filter/file oracle, busy port, v6.7 and rejected START"<<std::endl;
            p.link->click(); wait(S::Disconnected);
            fw->minorVersion=8;
            p.link->click(); wait(S::ConnectedIdle);
            p.motorOn->setChecked(false);
            p.start->click(); wait(S::Running);
            check(!w.m_netController && !w.m_isMeasuring,"independent control");
            p.stop->click(); wait(S::ConnectedIdle);
            p.motorOn->setChecked(true);
            std::cout<<"V2 PASS v6.8 no motor, independent START/STOP"<<std::endl;
            w.resize(1920,1080);
            w.show();
            pump(100);
            auto capture=[&](QString name) {
                pump(100);
                const auto path=qEnvironmentVariable("FPGA_SHOTS");
                if(path.isEmpty()) return;
                QDir().mkpath(path);
                QImage img(w.size()*2,QImage::Format_RGB32);
                img.setDevicePixelRatio(2);
                img.fill(QColor("#1E1E1E"));
                w.render(&img);
                const auto file=path+"/"+name+".png";
                check(img.save(file),"screenshot");
                const QImage saved(file);
                check(saved.size()==img.size(),"screenshot readback");
                const auto bg=saved.pixelColor(20,20);
                check(bg.alpha()==255 && bg.lightness()<60,"opaque dark screenshot background");
            };
            auto checkLayout=[&] {
                pump(80);
                auto rect=[&](QWidget *a){return QRect(a->mapTo(&w,QPoint()),a->size());};
                const auto display=rect(widget<QWidget>(w,"acqDisplayPane")), side=rect(p.side);
                std::cout<<"layout "<<w.width()<<" display="<<display.x()<<","<<display.width()
                         <<" side="<<side.x()<<","<<side.width()<<std::endl;
                check(!display.intersects(side) && display.width()>=300 && side.width()>=360 &&
                      side.right()<w.width() && w.m_sideToggle->isVisible() &&
                      w.rect().contains(rect(w.m_sideToggle)),"four panes fit");
                for(auto b:{p.stop,widget<QPushButton>(w,"btnStartMeasure")})
                    check(w.rect().contains(rect(b)) && b->visibleRegion().contains(b->rect().center()),"visible stops");
            };
            check(!p.side->isVisible(),"collapsed default");
            capture("01-collapsed");
            mouse(w.m_sideToggle);
            checkLayout();
            capture("02-channels");
            auto dark=[](QWidget *pane){
                auto image=pane->grab().toImage();
                int n=0,dim=0;
                for(int y=0;y<image.height();y+=8) for(int x=0;x<image.width();x+=8) {
                    ++n;
                    if(image.pixelColor(x,y).lightness()<120) ++dim;
                }
                check(n && dim*4>n*3,"dark pixels");
            };
            dark(p.table);
            p.tabs->setCurrentIndex(1);
            capture("03-timing");
            dark(p.chart);
            p.tabs->setCurrentIndex(2);
            MainWindow::testSample={{10,0}};
            fw->delayNext(0x24,10);
            p.start->click(); wait(S::Running);
            fw->advance(50000000);
            MainWindow::testSample={{10,fw->status().counts[7]}};
            waitFor([&]{return w.m_fpgaRun.observation.paired;},"paired STATUS");
            capture("04-status");
            dark(p.status);
            p.stop->click(); wait(S::ConnectedIdle);
            MainWindow::testSample.reset();
            w.resize(1280,768);
            w.m_nCards=1;
            w.rebuildDynamicUI();
            widget<QCheckBox>(w,"chkTileView")->setChecked(true);
            checkLayout();
            auto *statusTable=widget<QTableWidget>(*p.status,"statusTable");
            check(p.side->width()==360 && statusTable->isVisible(),"minimum width status pane");
            for(int row=0;row<statusTable->rowCount();++row) {
                const auto name=statusTable->item(row,0)->text();
                check(statusTable->columnWidth(0)>=statusTable->fontMetrics().horizontalAdvance(name)+6,
                      "status channel name clipped");
            }
            capture("05-tile-1280");
            widget<QCheckBox>(w,"chkTileView")->setChecked(false);
            checkLayout();
            w.m_nCards=8;
            w.rebuildDynamicUI();
            checkLayout();
            w.m_nCards=1;
            w.rebuildDynamicUI();
            checkLayout();
            auto scroll=widget<QScrollArea>(p,"paramScroll")->verticalScrollBar();
            scroll->setValue(scroll->maximum());
            p.link->click(); wait(S::Disconnected);
            p.port->setText("COM47");
            MSG msg{}; msg.message=WM_DEVICECHANGE;
            qintptr result=0;
            w.nativeEvent("windows_generic_MSG",&msg,&result);
            pump(310);
            check(p.port->text()=="COM47","hotplug preserved manual entry");
            p.link->click(); wait(S::ConnectedIdle);
            for(int mode:{1,0,2,3}) {
                p.start->click(); wait(S::Running);
                if(mode<2) {
                    w.m_cmbImagingMode->setCurrentIndex(mode);
                    w.onImagingConfigClicked();
                    check(w.m_editor && w.m_editor->isVisible() && !w.m_chkRealtimeImaging->isEnabled(),"editor open");
                    if(mode==1) {
                        auto *dialog=w.m_ringConfigDialog;
                        w.showMinimized();
                        pump(30);
                        // Offscreen may omit the native Hide notification on minimize.
                        QHideEvent hide;
                        QSpontaneKeyEvent::setSpontaneous(&hide);
                        w.eventFilter(dialog,&hide);
                        check(w.isMinimized() && !dialog->isHidden() && w.m_editor==dialog &&
                              !w.m_chkRealtimeImaging->isEnabled() && !w.m_btnImagingConfig->isEnabled() &&
                              !w.m_cmbImagingMode->isEnabled(),"minimize released editor lock");
                        w.showNormal();
                        pump(30);
                        check(w.m_editor==dialog && dialog->isVisible(),"editor lost on restore");
                    }
                } else if(mode==2) w.showRateWarning(800);
                else w.onSelectDirClicked();
                pump(30);
                const auto before=fw->frames().size();
                mouse(p.stop);
                wait(S::ConnectedIdle);
                const auto frames=fw->frames();
                check(std::any_of(frames.begin()+before,frames.end(),[](auto &b){return b.at(1)==0x23;}),"wire STOP");
                if(mode==1) {
                    w.m_ringConfigDialog->reject();
                    check(!w.m_editor && w.m_chkRealtimeImaging->isEnabled() &&
                          w.m_btnImagingConfig->isEnabled() && w.m_cmbImagingMode->isEnabled(),
                          "reject did not release editor lock");
                } else {
                    for(auto dialog:w.findChildren<QDialog*>()) if(dialog->isVisible()) dialog->reject();
                }
                pump(20);
            }
            check(!widget<QTextEdit>(w,"txtLog")->toPlainText().contains("参数已保存，准备下发"),"log separation");
            std::cout<<"V3 PASS 1920/1280, tabs/tile/groups, hotplug, real mouse STOP 0x23 x4"<<std::endl;
        }
        for(int version:{2,1,0}) {
            QTemporaryDir local;
            qputenv("LOCALAPPDATA",local.path().toLocal8Bit());
            const auto source=local.path()+(version==1?"/PAimage_FPGA_Minimal":"/PAEIICM");
            QDir().mkpath(source);
            const auto seed=source+"/config.json", target=local.path()+"/target.json";
            ConfigStore::save(seed,paf8::ControlConfig::makeDefault());
            if(version==1) {
                auto json=QJsonDocument::fromJson(read(seed)).object();
                json["schemaVersion"]=1;
                json["lockToQ"]=false;
                auto channels=json["channels"].toObject();
                for(auto key:channels.keys()) {
                    auto channel=channels[key].toObject();
                    channel["enabled"]=true;
                    channels[key]=channel;
                }
                json["channels"]=channels;
                write(seed,QJsonDocument(json).toJson());
            } else if(!version) write(seed,"{bad");
            const auto bytes=read(seed);
            FpgaControlWorkspace panel(target,fw,true);
            check(read(target)==bytes && read(seed)==bytes && QDir(source).entryList(QDir::Files).size()==1,"seed isolation");
            if(version==1) check(read(local.path()+"/config.v1.bak.json")==bytes,"backup location");
            if(!version) check(panel.log->toPlainText().contains("配置读取失败"),"bad seed");
            if(version==2) {
                check(QFile::setPermissions(target,QFile::ReadOwner),"read only target");
                panel.offline->click();
                QFile::setPermissions(target,QFile::ReadOwner|QFile::WriteOwner);
                check(panel.log->toPlainText().contains("保存失败"),"failed save indicated");
            }
        }
        std::cout<<"V4 PASS dark pixels, v1/v2/broken seed and read-only save"<<std::endl;
        qputenv("LOCALAPPDATA",temp.path().toLocal8Bit());
        for(int variant=0;variant<6;++variant) {
            clear();
            QSettings s(paimageSettingsPath(),QSettings::IniFormat);
            if(variant==1) s.setValue("Window/W",4000);
            if(variant==2) s.setValue("MotorScanLinkage/ParamsFile",motorFile);
            if(variant==3) s.setValue("MotorScanLinkage/Enabled",false);
            if(variant==4) s.setValue("MotorScanLinkage/DirControlMode",9);
            if(variant==5) write(motorFile,R"({"formatVersion":1,"direction":"CCW"})");
            s.sync();
            MainWindow w;
            int expected[]={1,2,2,3,3,2};
            check(w.m_directionMode==expected[variant],"migration mode");
            if(variant==4) check(s.value("MotorScanLinkage/DirControlMode").toInt()==9 && w.m_directionStatus.contains("非法"),"invalid preserved");
            write(motorFile,R"({"formatVersion":1,"direction":"CCW"})");
            w.m_motorScanMonitor->setParamsFile(motorFile);
            w.m_motorScanMonitor->tick();
            check(w.m_motorScanMonitor->fileSeen()==(w.m_directionMode==2),"JSON isolation");
            w.ensureRingConfigDialog();
            check(widget<QPushButton>(*w.m_ringConfigDialog,"motorScanParamsFileButton")->isEnabled()==(w.m_directionMode==2),"source selector");
            if(w.m_directionMode==2) {
                w.submitDirection(true,true,false);
                check(!w.m_geometry,"external ignores built in");
            }
        }
        std::cout<<"V5 PASS migration evidence, delayed JSON and input isolation"<<std::endl;
        clear();
        {
            QSettings prefs(paimageSettingsPath(),QSettings::IniFormat);
            prefs.setValue("MotorScanLinkage/DirControlMode",1);
            prefs.setValue("RingConfigDialog/Defaults/sectorStart",30);
            prefs.sync();
            MainWindow w;
            w.ensureRingConfigDialog();
            auto &dialog=*w.m_ringConfigDialog;
            auto &controller=*w.m_imagingController;
            auto &p=*w.m_fpga;
            p.motor->direction->click();
            p.offline->click();
            check(!w.m_geometry && dialog.acceptedManualOrigin()==210,"offline draft");
            controller.m_ringMode=true;
            controller.m_ringConfig.sectorStartDeg=210;
            const auto starts=controller.m_testSvcStarts;
            auto geometry=[&](bool motor,bool cw,int expected,double origin){
                w.submitDirection(motor,cw,false);
                check(dialog.motorLinked()==motor && controller.ringConfig().sectorCcw==expected &&
                      controller.ringConfig().sectorStartDeg==origin,"accepted geometry");
            };
            geometry(true,true,1,180);
            geometry(false,false,1,210);
            geometry(true,true,1,180);
            w.m_directionInverted=true;
            geometry(true,true,0,180);
            w.m_directionInverted=false;
            controller.m_svcResourcesActive=true;
            w.submitDirection(false,true,false);
            check(w.m_pendingGeometry && controller.ringConfig().sectorStartDeg==180 &&
                  controller.ringConfig().sectorCcw==0 && starts==controller.m_testSvcStarts,"deferred whole geometry");
            controller.m_svcResourcesActive=false;
            w.applyPendingGeometry();
            check(controller.ringConfig().sectorStartDeg==210,"resume accepted origin");
            dialog.show();
            for(auto spin:dialog.findChildren<QDoubleSpinBox*>())
                if(spin->toolTip().contains("九点钟")) spin->setValue(60);
            w.submitDirection(true,true,false);
            check(!dialog.motorLinked(),"editor guard");
            dialog.reject();
            w.applyPendingGeometry();
            geometry(false,true,1,210);
            std::cout<<"V6 PASS 180-210-180, inversion, draft cancel and resident service protection"<<std::endl;
            using Event=paimage::PhysicalRoundEvent;
            paimage::PhysicalRoundNormalizer rounds(2,[&](const Event &e){
                if(e.kind==Event::Kind::RoundStarted) w.bindRingRoundDirection({e.measurementSession,e.roundGeneration});
            });
            rounds.setStartupFilterTriggerCount(0);
            rounds.setTimeoutResetSec(0.1);
            rounds.beginSession(51);
            geometry(true,true,1,180);
            const auto first=rounds.classify(51,1,1000000);
            geometry(true,false,0,180);
            const auto second=rounds.classify(51,2,201000000);
            rounds.classify(51,3,202000000);
            geometry(true,true,1,180);
            const auto third=rounds.classify(51,4,203000000);
            auto bound=[&](auto c,int direction){
                const auto v=w.m_ringRoundDirection.find({c.measurementSession,c.roundGeneration});
                check(v && v->sectorCcw==direction,"synchronous binding");
            };
            bound(first,1); bound(second,0); bound(third,1);
            bound(rounds.classify(51,2,204000000),0);
            rounds.beginSession(52);
            bound(rounds.classify(52,1,205000000),1);
            pump(30);
            std::cout<<"V7 PASS timeout/count same-call boundary, late frame and session restart"<<std::endl;
            paf8::ControllerSnapshot snap;
            snap.warmupBoundaryTicks=5*paf8::kClockHz;
            const QString fault="缺少所选通道 / 触发顺序异常";
            w.m_lblImagingStatus->setText(fault);
            const auto oldMode=w.m_directionMode;
            for(int mode:{1,2,3}) {
                w.m_directionMode=mode;
                for(auto state:{S::Stopping,S::Disconnected,S::Running}) {
                    snap.state=S::Running;
                    snap.takeover=false;
                    snap.runOrigin=std::chrono::steady_clock::now();
                    w.updateWarmup(snap);
                    check(!w.m_lblFpgaWarmupStatus->isHidden() &&
                          w.m_lblFpgaWarmupStatus->text()=="激光预热中，剩余 5.0 s" &&
                          w.m_lblImagingStatus->text()==fault,"warmup isolation");
                    snap.state=state;
                    snap.takeover=state==S::Running;
                    w.updateWarmup(snap);
                    check(w.m_lblFpgaWarmupStatus->isHidden() && w.m_lblImagingStatus->text()==fault,
                          "hide estimate");
                }
            }
            w.m_directionMode=oldMode;
            std::cout<<"V8 PASS modes 1/2/3, warmup separate from faults, stop/disconnect/takeover"<<std::endl;
            snap.takeover=false;
            snap.connectionGen=4;
            snap.activeRunId=7;
            snap.report=paf8::Status{2,0,false,7,{}};
            FpgaAcqObservation o;
            for(int acq:{500,498,502}) {
                o.begin(1,4,7,10,23,true);
                snap.report->counts[7]=500;
                check(o.sample(snap,10,23+acq) && o.describe(true).contains(acq==500?"增量 500 | 估算差值 0":acq==498?"差值 +2":"差值 -2"),"signed deltas");
                check(!o.sample(snap,10,1000) && o.acquired==quint64(23+acq),"no unpaired refresh");
            }
            o.begin(2,4,7,11,0,false);
            check(o.sample(snap,11,23) && !o.describe(true).contains("差值") && !o.describe(false).contains("差值"),"late start / missing final");
            snap.report->counts[7]=UINT32_MAX;
            check(!o.sample(snap,11,24) && o.invalid,"saturation");
            std::cout<<"V9 PASS 500/500, +2, unaligned, -2, saturation, unchanged report"<<std::endl;
            auto wait=[&](S target){
                waitFor([&]{return p.bridge.controller.snapshot().state==target;},"session transition");
                p.refresh(); w.pollFpga();
            };
            p.link->click(); wait(S::ConnectedIdle);
            MainWindow::testSample={{90,20}};
            check(w.fpgaDiagnostic().size()==3,"idle metadata only");
            p.start->click();
            MainWindow::testSample={{90,22}};
            wait(S::Running);
            check(w.m_fpgaRun.observation.base==20 && w.fpgaDiagnostic()["startConfirmed"].toBool(),"early pulse baseline");
            MainWindow::testSample={{91,0}};
            w.pollFpga();
            check(!w.m_fpgaRun.observation.aligned && w.m_fpgaRun.observation.session==91,"new session");
            const auto old=w.m_fpgaRun.sequence;
            p.stop->click(); wait(S::ConnectedIdle);
            // Skip the entire Running UI interval and let a one-step plan
            // finish on the firmware clock before the first UI poll.
            p.motor->total->setText("1");
            fw->delayNext(0x22,10);
            p.start->click();
            QElapsedTimer deadline;
            deadline.start();
            while(p.bridge.controller.snapshot().state==S::Starting && deadline.elapsed()<1000) QThread::msleep(1);
            check(p.bridge.controller.snapshot().state==S::Running,"short run started");
            fw->advance(UINT64_C(1000000000000));
            while(p.bridge.controller.snapshot().state==S::Running && deadline.elapsed()<2000) QThread::msleep(1);
            check(!w.m_fpgaRun.confirmed,"no UI poll before DONE");
            w.pollFpga();
            check(w.m_fpgaRun.confirmed,"short confirmation recovered");
            check(w.m_fpgaRun.sequence==old+1 && w.m_fpgaRun.observation.aligned,"new run");
            wait(S::ConnectedIdle);
            check(w.m_fpgaRun.finalCounts && w.m_fpgaRun.ended,"DONE final");
            check(w.m_fpgaRun.details().contains("counts"),"confirmed counts retained");
            p.link->click(); wait(S::Disconnected);
            MainWindow::testSample={{92,0}};
            w.pollFpga();
            check(!w.diagnosticAcquisitionSnapshot({},"measure").contains("fpga") && w.m_observationTooltip.isEmpty(),"no stale history");
            p.link->click(); wait(S::ConnectedIdle);
            p.start->click(); wait(S::Running);
            fw->dropNext(0x24);
            p.stop->click(); wait(S::Disconnected);
            check(!w.m_fpgaRun.finalCounts && !w.m_fpgaRun.details().contains("counts"),"reopened STOP unconfirmed");
            MainWindow::testSample.reset();
            std::cout<<"V10 PASS two sessions/runs, sub-poll DONE/disconnect, stale omission, unconfirmed STOP"<<std::endl;
        }
        for(QString test:{"offline","connecting","starting","running","takeover","stopping","uncertain"}) {
            clear();
            fw=MainWindow::testFirmware=std::make_shared<paf8::SimulatedPaf8Firmware>();
            fw->minorVersion=8;
            MainWindow w;
            auto &p=*w.m_fpga;
            auto state=[&]{return p.bridge.controller.snapshot().state;};
            w.show();
            if(test!="offline") {
                if(test=="takeover") fw->setStatus({2,0,false,55,{}});
                if(test=="connecting") fw->delayNext(0x20,100);
                p.link->click();
                if(test!="connecting") {
                    waitFor([&]{return state()==(test=="takeover"?S::Running:S::ConnectedIdle);},"close setup");
                    p.refresh();
                    if(test!="takeover") {
                        if(test=="starting") fw->delayNext(0x21,100);
                        p.start->click();
                        if(test!="starting") waitFor([&]{return state()==S::Running;},"running before close");
                    }
                }
                if(test=="stopping") {fw->delayNext(0x23,100);p.stop->click();}
                if(test=="uncertain") fw->offline=true;
            }
            auto published=std::make_shared<std::atomic<int>>(0);
            const auto output=temp.path()+"/close/recon_png";
            if(test=="running") {
                QDir().mkpath(output);
                w.m_ringVideoRecorder=std::make_unique<RingVideoRecorder>([published](const auto &receipt){
                    if(receipt.publishedPair()) ++*published;
                });
                w.m_ringVideoRecorder->setConfig({true,640,24});
                w.m_ringVideoRecorder->beginMeasurement(9);
                QImage frame(640,640,QImage::Format_RGB32);
                frame.fill(Qt::green);
                w.m_ringVideoRecorder->submitFrame({9,0},output,"close",frame,frame,true);
                w.queueTerminalPng({9,0},{output,"close",782},31,1,64,[](const std::atomic_bool*){
                    QImage image(ring_png::kEdge,ring_png::kEdge,QImage::Format_ARGB32);
                    image.fill(Qt::white);
                    return ring_png::Pair{image,image};
                });
            }
            w.close(); w.close();
            if(test=="uncertain") {
                waitFor([&]{return state()==S::Uncertain && !w.m_fpgaClosePending;},"uncertain pending released");
                check(w.isEnabled() && !w.m_closing && w.isVisible(),"recoverable close");
                fw->offline=false;
                p.refresh();
                mouse(p.stop);
                waitFor([&]{return state()==S::Disconnected;},"retry stop");
                w.close();
            }
            waitFor([&]{return w.m_closeReady;},"async close ready");
            if(test=="running")
                check(*published==1 && QDir(output).entryList({"*.png"},QDir::Files).size()==2,"video and PNG close receipts");
            if(test=="offline") check(fw->opens()==0 && fw->frames().empty(),"no implicit STOP");
        }
        std::cout<<"V11 PASS repeated close in seven states, video/PNG pairs and uncertain recovery"<<std::endl;
        auto clean=[](QString root) {
            check(QFileInfo::exists(root+"/"+QStringLiteral(PAIMAGE_EXECUTABLE_NAME)),"native executable");
            check(!QFileInfo::exists(root+"/PAimageReceiverDiagnostics.exe"),"legacy unversioned executable");
            QDirIterator it(root,QDir::Files|QDir::Dirs|QDir::NoDotAndDotDot,QDirIterator::Subdirectories);
            while(it.hasNext()) {
                it.next();
                const auto name=it.fileName().toLower();
                check(!name.endsWith(".ini") && !name.endsWith(".json") && !name.endsWith(".png") &&
                      !name.endsWith(".log") && name!="app_log.txt" && name!="trace" && name!="diagnostics" && name!="paimage-traces" && name!="paimage-diagnostics","dirty bin");
            }
        };
        clean(dir+"/../bin");
        if(qEnvironmentVariableIsSet("FPGA_DELIVERY_BIN")) clean(qEnvironmentVariable("FPGA_DELIVERY_BIN"));
        clear();
        std::cout<<"V12 PASS clean runtime directories"<<std::endl;
    }
