    // Shared fixture: compile this same entry against the pinned baseline with
    // PAE_RAW_REPLAY_BASELINE, then compare the paired UTF-free byte streams
    // and the independently asserted order/directory/audit receipts.
    static void rawSessionReplay(const QStringList& args) {
        const auto setting = [&](const QString& flag, const QString& fallback = {}) {
            const int index = args.indexOf(flag);
            return index >= 0 && index + 1 < args.size() ? args.at(index+1) : fallback;
        };
        const int controls = setting("--controls", "1").toInt();
        const auto hot=setting("--hot");
        const auto imageEnd=setting("--image-end");
        const bool verifyImage=!imageEnd.isEmpty();
        const bool timeoutOnly = args.contains("--timeout") || hot=="unbounded" || hot=="idle" ||
            (verifyImage && imageEnd!="count" && imageEnd!="under" && imageEnd!="short");
        const bool benchmark=args.contains("--refresh-benchmark");
        const bool combined=benchmark && args.contains("--tile-image-save");
        const bool two = args.contains("--two-cards") || benchmark;
        const bool missing = args.contains("--missing-packet");
        const bool switchImage = args.contains("--switch-image");
        const bool shorterImage = args.contains("--short-image");
        const bool rapid = args.contains("--rapid");
        const QString applyAt = setting("--apply-at");
        const bool applyNow = applyAt == "pre" || applyAt == "listen" || applyAt == "image-fail";
        const bool applyWaiting = applyAt == "pending" || applyAt == "running" || applyAt == "retry" || applyAt == "rebuild";
        const int count = benchmark ? 4 : two ? 2 : 1;
        const int skip = imageEnd.startsWith("overlap-") ? 6 : 0;
        const bool revisions = imageEnd=="overlap-revisions";
        const int logical = benchmark ? 400 : revisions ? 14 : verifyImage ? 80 + skip : switchImage ? 16 : 8;
        const int alines = logical * count;
        const int imageLogical = shorterImage ? logical-4 : logical;
        const double timeoutSec = revisions ? 1.5 : hot=="unbounded" || imageEnd=="long" || imageEnd=="exact" || imageEnd=="late-video" || imageEnd=="overrun-race" ? 0 :
            verifyImage ? 0.8 : switchImage ? 7.0 : 0.4;
        constexpr int samples = 1000, duration = 4*samples, payload = 1440, delay = 1000;
        check(controls >= 0 && controls <= 3 && (!missing || two), "valid raw replay flags");
        QTemporaryDir temp;
        // Optional audit directory for the two-revision replay only. The
        // existing empty-directory guard also protects this entry point.
        const QString auditRoot=revisions ? qEnvironmentVariable("PAE_OVERLAP_REPLAY_OUTPUT") : QString{};
        const QString rootName=setting("--output",auditRoot.isEmpty()?temp.path():auditRoot);
        check(!rootName.isEmpty() && QDir().mkpath(rootName), "replay output");
        const QDir root(rootName);
        check(root.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).empty(), "new dedicated replay output only");
        DiagnosticRecorder::Options diag;
        diag.rootDirectory = root.filePath("diagnostics");
        auto* recorder = DiagnosticRecorder::initialize(diag);
        check(recorder && !recorder->runDirectory().isEmpty(),"production diagnostics available");
        const auto shutdownDiagnostics=std::shared_ptr<void>(nullptr,[](void*){DiagnosticRecorder::shutdown();});
        QSettings prefs(paimageSettingsPath(), QSettings::IniFormat);
        prefs.clear();
        if (benchmark) prefs.setValue("DisplayParams/RefreshRate",setting("--rate","1"));
        if (args.contains("--fpga-faults")) prefs.setValue("SaveParams/FileSuffix","test01");
        RoundPolicySettings::save(prefs,{quint64(controls),(applyNow || applyWaiting) ? !timeoutOnly : timeoutOnly});
        prefs.beginGroup("RingConfigDialog/Defaults");
        prefs.setValue("totalAlines",alines-skip*count); prefs.setValue("scanOverlapAlines",skip*count); prefs.setValue("timeoutResetSec",timeoutSec);
        prefs.setValue("block",4); prefs.setValue("fovMm",4); prefs.setValue("gridMm",0.1);
        prefs.setValue("exactFbpEnabled",true); prefs.setValue("ringVideoEnabled",switchImage || (verifyImage && !revisions && imageEnd!="video-off"));
        prefs.setValue("ringVideoResolution",640);
        for(int c=0;c<8;++c) prefs.setValue(QString("ch%1").arg(c),c<count);
        prefs.endGroup(); prefs.sync();
        LoopbackCard first("127.0.0.2");
        std::unique_ptr<LoopbackCard> second;
        if(two) second=std::make_unique<LoopbackCard>("127.0.0.3");
        std::unique_ptr<LoopbackCard> third,fourth;
        if (benchmark) {
            third=std::make_unique<LoopbackCard>("127.0.0.4");
            fourth=std::make_unique<LoopbackCard>("127.0.0.5");
        }
        LoopbackCard* cards[]={&first,second.get(),third.get(),fourth.get()};
        if (args.contains("--scan-board")) {
            MainWindow::testFirmware=std::make_shared<paf8::SimulatedPaf8Firmware>();
            MainWindow::testFirmware->minorVersion=8;
        }
        MainWindow w;
#ifdef MAINWINDOW_START_TEST_SEAM
        if (args.contains("--fpga-faults")) {
            check(w.m_fpga->log->toPlainText().contains("配置读取失败"),"broken config fallback");
            check(MainWindow::testFirmware->opens()==0,"no automatic serial action");
        }
#endif
        w.m_localBindIP="127.0.0.1"; w.m_bitsPerChannel=32; w.m_sampleIntervalNs=4;
        w.m_cmbImagingMode->setCurrentIndex(1);
        widget<QLineEdit>(w,"edtDataTime")->setText(QString::number(applyAt=="rebuild" ? duration-400 : duration));
        widget<QLineEdit>(w,"edtADelay")->setText(QString::number(delay));
        widget<QLineEdit>(w,"edtBDelay")->setText(QString::number(delay));
        widget<QLineEdit>(w,"edtSaveDir")->setText(root.filePath("data"));
        widget<QLineEdit>(w,"edtTriggersPerFile")->setText(args.contains("--gate-raw") ? "3" : verifyImage ? "1000" : "100");
        if (!args.contains("--fpga-faults")) widget<QLineEdit>(w,"edtFileSuffix")->setText("oracle");
        if (benchmark || args.contains("--fpga-faults")) {
            w.resize(1920,1080);
            w.show();
            pump(80);
            checkHiddenSettings(w);
        }
#ifndef PAE_RAW_REPLAY_BASELINE
        if (switchImage) {
            const auto before=w.m_acquisitionRoundPlan;
            w.m_cmbImagingMode->setCurrentIndex(0);
            check(before.logicalTriggers==w.m_acquisitionRoundPlan.logicalTriggers &&
                  before.startupControls==w.m_acquisitionRoundPlan.startupControls &&
                  before.disableCount==w.m_acquisitionRoundPlan.disableCount &&
                  before.timeoutSec==w.m_acquisitionRoundPlan.timeoutSec,
                  "imaging mode does not change next source cadence");
            w.m_cmbImagingMode->setCurrentIndex(1);
        }
#endif
        const auto applyPolicy=[&](bool disable) {
            w.ensureRingConfigDialog();
            auto& dialog=*w.m_ringConfigDialog;
            widget<QCheckBox>(dialog,"ringDisableCountBoundary")->setChecked(disable);
            QString error;
            if (applyAt=="image-fail") {
                widget<QSpinBox>(dialog,"ringAlinesPerBlock")->setValue(3);
                check(!dialog.applyConfig(&error) && error.contains(QStringLiteral("分轮设置已接收")),
                      "rejected image cannot block valid raw policy");
                QMetaObject::invokeMethod(&dialog,"reject",Qt::DirectConnection);
                check(dialog.disableCountBoundary()==disable,"Cancel retains submitted raw fields");
            } else {
                check(dialog.applyConfig(&error),"ordinary Apply accepted");
            }
            check(w.m_acquisitionRoundPlan.disableCount==disable &&
                  w.m_acquisitionRoundPlan.logicalTriggers==logical &&
                  w.m_acquisitionRoundPlan.acceptedRevision>0,"latest accepted policy stored");
        };
        if (applyAt=="pre") applyPolicy(timeoutOnly);
#ifdef MAINWINDOW_START_TEST_SEAM
        struct Deferred {
            std::mutex mutex;
            TriggerGroupConstPtr first, last;
            FrontendPreprocessor::RingSink feed;
            paimage::HostOutput::FrontendImagingGateClosedSink gate;
            paimage::RoundIdentity old;
            std::uint64_t threshold=0;
            std::atomic<int> gates{0};
            std::atomic<bool> validGate{true};
        };
        const auto deferred=std::make_shared<Deferred>();
        if (revisions) NetworkController::testWrapRingCallbacks=[deferred](auto& feed,auto& gate) {
            deferred->feed=feed;
            deferred->gate=gate;
            feed=[deferred](const TriggerGroupConstPtr& frame) {
                if (frame && frame->roundGeneration==0) {
                    std::lock_guard<std::mutex> lock(deferred->mutex);
                    if (frame->logicalTriggerIndex==0) {
                        deferred->first=frame; // hold one real prefix frame until revision 2
                        return ImagingSubmitResult::Accepted;
                    }
                    if (frame->logicalTriggerIndex==13) deferred->last=frame;
                }
                return deferred->feed(frame);
            };
            gate=[deferred](paimage::RoundIdentity round,std::uint64_t cap) {
                if (cap!=14 || round.roundGeneration!=std::uint64_t(deferred->gates.load()))
                    deferred->validGate=false;
                if (!round.roundGeneration) {
                    deferred->old=round;
                    deferred->threshold=cap;
                } else {
                    // Corrupt only the notification, after the real P+1 admission decision.
                    const std::uint64_t caps[]={14,14,12,13,15};
                    deferred->gate(round,round.roundGeneration<5 && cap==14 ? caps[round.roundGeneration] : 0);
                }
                ++deferred->gates;
            };
        };
#endif
        w.startListeningWithIPs(benchmark ? QVector<QString>{"127.0.0.2","127.0.0.3","127.0.0.4","127.0.0.5"} :
                                two ? QVector<QString>{"127.0.0.2","127.0.0.3"} :
                                     QVector<QString>{"127.0.0.2"}, QStringLiteral("explicit_target_ips"));
        check(w.m_isListening,"raw oracle listen");
        auto& net=*w.m_netController;
        if (applyAt=="rebuild") widget<QLineEdit>(w,"edtDataTime")->setText(QString::number(duration));
        if (applyNow && applyAt!="pre") applyPolicy(timeoutOnly);
        int starts=0;
        quint64 autoRequest=0;
        const bool legacyGate=args.contains("--gate-baseline");
        const bool manual=args.contains("--manual-save");
        const auto selectWriter=[&] {
            if (manual) widget<QPushButton>(w,"btnToggleSave")->click();
            else widget<QCheckBox>(w,"chkAutoSave")->click();
            waitFor([&]{return net.isSaving() && (manual || net.autoSaveEnabled());},"explicit writer ready");
            autoRequest=net.autoSaveRequestId();
            check(manual || autoRequest>0,"explicit auto request identity");
        };
        if (applyAt=="retry") {
            w.onStartMeasureClicked();
            for (int c=0;c<count;++c) cards[c]->expectCommand(paimage::configCommand(duration,delay,delay));
            applyPolicy(timeoutOnly);
            waitFor([&]{return !w.m_measurementConfigFrozen;},"deliberately missed CONFIG ACK fails start");
            for (int c=0;c<count;++c) {
                int retries=0;
                while(cards[c]->commandAvailable()) {
                    cards[c]->expectCommand(paimage::configCommand(duration,delay,delay));
                    ++retries;
                }
                check(retries==3,"only normal CONFIG retries, no START");
            }
            check(!w.m_isMeasuring && net.physicalRoundSnapshot().policy.revision==
                  w.m_acquisitionRoundPlan.acceptedRevision,
                  "failed ACK does not discard the accepted empty-round policy");
        }
        const auto startRaw=[&](int plannedAlines,int plannedControls,bool planTimeoutOnly,int plannedChannels) {
            const int plannedL=plannedAlines/plannedChannels;
            ++starts;
            const auto* priorDialog=w.m_ringConfigDialog;
            const int priorSvcStarts=w.m_imagingController->m_testSvcStarts;
            w.onStartMeasureClicked();
            if (starts==1 && applyAt=="rebuild") applyPolicy(timeoutOnly);
            for(int c=0;c<count;++c) cards[c]->expectCommand(paimage::configCommand(duration,delay,delay));
            if(starts==1 && applyAt=="pending") {
                applyPolicy(!timeoutOnly);
                applyPolicy(timeoutOnly);
            }
            for(int c=0;c<count;++c) cards[c]->send(8000,std::vector<unsigned char>(60));
            waitFor([&]{return w.m_isMeasuring;},"raw CONFIG then START");
            for(int c=0;c<count;++c) cards[c]->expectCommand(paimage::startCommand());
#ifdef MAINWINDOW_START_TEST_SEAM
            if (args.contains("--fpga-faults")) {
                using State = paf8::ControllerState;
                auto &panel=*w.m_fpga;
                auto wait=[&](State target) {
                    waitFor([&]{return panel.bridge.controller.snapshot().state==target;},"FPGA during raw");
                    panel.refresh();
                    w.pollFpga();
                };
                auto board = MainWindow::testFirmware;
                board->busy = true;
                panel.link->click(); wait(State::Disconnected);
                board->busy = false;
                panel.link->click(); wait(State::ConnectedIdle);
                panel.motorOn->setChecked(false);
                panel.start->click();
                check(panel.bridge.controller.snapshot().state==State::ConnectedIdle,"v6.7 reject during capture");
                panel.motorOn->setChecked(true);
                board->rejectNext(0x22,1);
                panel.start->click(); wait(State::ConnectedIdle);
                check(!w.m_fpgaRun.confirmed && w.m_isMeasuring,"rejected board START did not stop acquisition");
                panel.motor->total->setText("55");
                panel.start->click(); wait(State::Running);
                panel.stop->click(); wait(State::ConnectedIdle);
                panel.link->click(); wait(State::Disconnected);
                check(w.m_isMeasuring && !cards[0]->commandAvailable(),"independent raw command stream");
            }
#endif
            const auto s=net.physicalRoundSnapshot();
            check(s.measurementSession && s.roundGeneration==0 && s.configuredLogicalTriggersPerRound==quint64(plannedL) &&
                  s.startupFilterTriggerCount==quint64(plannedControls) && s.disableCountBoundary==planTimeoutOnly,
                  "frozen source plan and fresh identity");
#ifndef PAE_RAW_REPLAY_BASELINE
            check(net.activeAcquisitionSource() && s.policy.totalAlines==plannedAlines &&
                  s.policy.channelCount==plannedChannels &&
                  net.activeAcquisitionSource()->source.samplesPerTrig()==samples &&
                  net.activeAcquisitionSource()->source.nCards==count &&
                  net.activeAcquisitionSource()->source.targetIPs.size()==std::size_t(count),
                  "acquisition-owned A/C/L/K, exact targets and sample shape");
            if (!(starts==1 && (applyAt=="rebuild" || applyAt=="pending")))
                check(w.m_ringConfigDialog==priorDialog,"raw START does not construct an imaging dialog");
            check(w.m_imagingController->m_testSvcStarts==priorSvcStarts,
                  "raw START does not reopen imaging; old terminal may still be draining");
#endif
            if (!benchmark || combined) selectWriter(); // Same input window on baseline and candidate: after raw START, before triggers.
            if (args.contains("--fpga-faults")) checkHiddenSettings(w);
            return s.measurementSession;
        };
        struct Column { int tag; bool missing; };
        struct Round {
            quint64 session, round; QString dir; int fileSequence;
            std::array<std::vector<Column>,2> column;
            int expectedL=-1;
            bool variable=false;
        };
        std::vector<Round> expected;
        const auto enter=[&](quint64 session, int round) {
            if (!manual) waitFor([&]{return !net.lookupAutoSaveRoundDirectory(session,round).isEmpty();},"round bound before raw delivery");
            const QString directory=manual ? widget<QLineEdit>(w,"edtSaveDir")->text() : net.lookupAutoSaveRoundDirectory(session,round);
            check(QFileInfo(directory).absolutePath()==root.absolutePath(),"round owns a direct output directory");
            const auto reused=std::count_if(expected.cbegin(),expected.cend(),[&](const auto& r){return r.dir==directory;});
            if (!manual && (expected.empty() || expected.front().session==session))
                check(!reused && QFileInfo(directory).fileName().toInt()==round+1,
                      "source boundaries use sequential round folders without aliases");
            expected.push_back({session,quint64(round),directory,int(reused),{}});
        };
        int tag=0;
        // Separate the trigger header from the amplitude again on decode: the
        // exact integer waveform identifies trigger, card, sample and lane.
        const auto value=[](int tag,int card,int lane,int sample) {
            const int v=16*tag+5*card+(sample%4)+1;
            return lane ? -v : v;
        };
        const auto packets=[&](int card,int number,int tag,bool omit,int lo=0,int hi=999) {
            for(int off=0;off<samples*8;off+=payload) {
                if(off/payload<lo || off/payload>=hi || (omit && off/payload==2)) continue;
                const int len=(std::min)(payload,samples*8-off);
                std::vector<unsigned char> packet(len+4);
                const auto seq=paimage::maskTriggerSeq(number);
                packet[0]=off/payload; packet[2]=seq&255; packet[3]=seq>>8;
                for(int i=0;i<len;i+=8) {
                    const auto sample=(off+i)/8;
                    const std::int32_t a=value(tag,card,0,sample), b=value(tag,card,1,sample);
                    std::memcpy(packet.data()+4+i,&b,4); std::memcpy(packet.data()+8+i,&a,4);
                }
                cards[card]->send(8001+card,packet);
            }
        };
        const auto emitTrigger=[&](int number,bool scan,bool gap=false,bool delayed=false,bool duplicate=false) {
            const int id=++tag;
            if(delayed) packets(1,number,id,false,0,1);
            packets(0,number,id,false);
            if(two) {
                if(delayed) pump(15); // slow card completes after card 0's Count edge
                packets(1,number,id,gap,delayed?1:0);
            }
            if(scan) for(int c=0;c<count;++c) expected.back().column[c].push_back({id,c==1 && gap});
            if(duplicate) {pump(8); packets(0,number,id,false); if(two) packets(1,number,id,false);}
            pump(8);
        };
        const auto prefix=[&](int& trigger){for(int i=0;i<controls;++i) emitTrigger(trigger++,false);};
        const auto stopRaw=[&](bool waitAfter) {
            pump(25); // allow the last accepted receiver callbacks to publish
            const auto before=net.physicalRoundSnapshot();
#ifdef MAINWINDOW_START_TEST_SEAM
            if(args.contains("--fpga-faults")) {
                w.resize(1280,768);
                w.show();
                pump(30);
                mouse(widget<QPushButton>(w,"btnStartMeasure"));
            } else
#endif
                w.onStartMeasureClicked();
            for(int c=0;c<count;++c) cards[c]->expectCommand(paimage::stopCommand());
            check(!w.m_isMeasuring,"local STOP");
            if (args.contains("--fpga-faults")) checkHiddenSettings(w);
            if (legacyGate) {
                check(net.isSaving(),"baseline STOP retains raw request");
                // Close the raw request explicitly at the same fence; do not
                // inject a user-aborted video seal in this normal STOP comparison.
                net.stopSaving();
                if(!manual) net.disableAutoSave();
                QSignalBlocker lock(widget<QCheckBox>(w,"chkAutoSave"));
                widget<QCheckBox>(w,"chkAutoSave")->setChecked(false);
            } else {
                check(!net.isSaving()&&!w.m_chkRealtimeImaging->isChecked()&&!w.m_chkRealtimeImaging->isEnabled()
                      && !widget<QCheckBox>(w,"chkAutoSave")->isChecked()&&!widget<QCheckBox>(w,"chkAutoSave")->isEnabled()
                      && !widget<QPushButton>(w,"btnToggleSave")->isEnabled(),"success closes all session controls and writer");
                w.onUpdateStatistics();
            }
            for(int c=0;c<count;++c) packets(c,60000,123,false); // post-fence data must not become a file
            if(waitAfter) pump(int((timeoutSec+0.12)*1000));
            const auto after=net.physicalRoundSnapshot();
#ifndef PAE_RAW_REPLAY_BASELINE
            check(before.measurementSession==after.measurementSession && before.roundGeneration==after.roundGeneration &&
                  before.timeoutBoundaryResets==after.timeoutBoundaryResets &&
                  !net.activeAcquisitionSource(), "successful STOP cannot create an idle Timeout boundary");
#endif
            return QJsonObject{{"session",QString::number(before.measurementSession)},
                {"beforeRound",QString::number(before.roundGeneration)},{"afterRound",QString::number(after.roundGeneration)},
                {"timeoutDelta",QString::number(after.timeoutBoundaryResets-before.timeoutBoundaryResets)}};
        };
        const auto session=startRaw(alines,controls,applyAt=="running" ? !timeoutOnly : timeoutOnly,count);
        if (benchmark) {
#include "mainwindow_refresh_benchmark.inc"
            return;
        }
        if (applyAt=="running") {
            applyPolicy(!timeoutOnly);
            applyPolicy(timeoutOnly);
            check(net.physicalRoundSnapshot().disableCountBoundary==timeoutOnly &&
                  !first.commandAvailable() && (!two || !second->commandAvailable()),
                  "Apply before first distinct takes effect without resending CONFIG/START");
        }
        int next=paimage::kTriggerSeqModulus-12; // Cross the actual 15-bit rollover.
        enter(session,0);
        if(args.contains("--v4-skew")) {
            paimage::CardSequenceSkewSnapshot s;
            s.measurementSession=session;
            s.detected=true;
            s.cardCount=2;
            s.referenceCard=0;
            s.cardObserved[0]=s.cardObserved[1]=true;
            s.offsetFromReference[1]=1;
            auto post=[&]{QMetaObject::invokeMethod(&net,[&net,s]{emit net.sequenceSkewDetected(s);},
                                                     Qt::QueuedConnection);};
            post();post();pump(50);
            check(w.m_skewSession==session && w.m_skewWarning &&
                  w.m_skewWarning->windowModality()==Qt::NonModal &&
                  w.m_lblStats[0]->styleSheet().contains("#752a24"),"V13 real warning and color");
            auto first=w.m_skewWarning.data();
            post();pump(20);
            check(w.m_skewWarning.data()==first,"V13 single warning");
            stopRaw(false);
            const auto nextSession=startRaw(alines,controls,timeoutOnly,count);
            check(nextSession!=session,"V13 session advanced");
            post();pump(50);
            check(!w.m_skewSession && !w.m_lblStats[0]->styleSheet().contains("#752a24"),
                  "V13 old queued alert ignored");
            w.m_lblStats[0]->setStyleSheet("color:#752a24;");
            w.clearSequenceSkew();
            check(w.m_lblStats[0]->styleSheet()==w.m_statsStyle[0],"V13 clear without popup");
            stopRaw(false);
            w.onStartListenClicked();
            waitFor([&]{return !w.m_netController;},"V13 listener stopped");
            std::cout<<"V13 PASS queued stale session, one nonmodal QMessageBox, actual label reset\n";
            return;
        }
        quint64 newSession=0;
        QJsonArray stops;
#ifndef PAE_RAW_REPLAY_BASELINE
        if (args.contains("--gate-raw")) {
            check(two,"two cards required for late-contribution/backlog matrix");
            std::atomic<bool> armed{false}, paused{false}, release{false};
            // In the real serialized card-0 writer, hold a capacity rollover.
            // Card 1, the receiver, the network fence and UI are not blocked.
            auto *saver=NetworkDiagnosticTestAccess::saver(net,0);
            const auto conn=QObject::connect(saver,&FileSaver::fileRolled,saver,[&](int,const QString&,quint64,quint64,int,int,int,bool){
                if (!armed.load() || paused.exchange(true)) return;
                QElapsedTimer timer;timer.start();while(!release.load() && timer.elapsed()<4000) QThread::msleep(1);
            },Qt::DirectConnection);
            auto& ctl=w.m_fpga->bridge.controller;
            auto board=MainWindow::testFirmware;
            if (args.contains("--scan-board")) {
                check(ctl.connectAsync("SIM"),"open board");
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::ConnectedIdle;},"connected");
                auto c=paf8::ControlConfig::makeDefault();
                c.motor={2,8002,true};
                c.channels[0]={false,1000,10,100};
                c.channels[7]={false,2000,20,100};
                c.switches={true,false,false,false,true};
                check(ctl.startRun(paf8::Paf8Protocol::compile(c,810)),"scan start");
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::Running;},"scan running");
                pump(2);
            }
            prefix(next);
            const bool change=args.contains("--scan-change");
            if (change) {
                waitFor([&]{return net.physicalRoundSnapshot().physicalDistinctObserved==1;},"first prefix");
                w.ensureRingConfigDialog();
                auto& dialog=*w.m_ringConfigDialog;
                widget<QCheckBox>(dialog,"ringChannel1")->setChecked(false);
                widget<QCheckBox>(dialog,"ringChannel2")->setChecked(true);
                QString error;
                check(dialog.applyConfig(&error) && dialog.acceptedChannelMask()==5,"next round channels");
                motor_scan_linkage::Params p;
                p.hasDirection=true;p.directionCcw=true;
                w.onMotorScanLinkageParams(p);
                check(w.m_motorDirectionApplied && !first.commandAvailable() && !second->commandAvailable(),
                      "direction request without acquisition commands");
            }
            const int firstN=timeoutOnly?10:logical;
            for (int i=0;i<firstN;++i) emitTrigger(next++,true,missing && i==3,i==firstN-1,i==2);
            waitFor([&]{return net.physicalRoundSnapshot().roundGeneration==1;},"real Count or Timeout edge");
            enter(session,1);prefix(next);armed=true;
            for(int i=0;i<6;++i) emitTrigger(next++,true);
            waitFor([&]{return paused.load();},"real save lane held on rollover");
            if (args.contains("--scan-board") && args.contains("--control-first")) {
                board->advance(300000000);
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::ConnectedIdle;},"early DONE");
                w.m_fpga->refresh();
                w.m_fpga->returnMotor_->click();
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::Running;},"early return");
                board->advance(300000000);
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::ConnectedIdle;},"return DONE");
                check(board->status().counts[0]==8002 && !board->status().counts[7] &&
                      !cards[0]->commandAvailable() && !cards[1]->commandAvailable(),"return isolation");
                auto count=board->frames().size();
                auto plan=paf8::Paf8Protocol::compile(paf8::ControlConfig::makeDefault(),812);
                check(ctl.startRun(plan),"next ordinary");
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::Running;},"next START");
                ctl.stopRun();waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::ConnectedIdle;},"next STOP");
                std::cout<<"R06 tail held return STEP=8002 DAQ=0 next=812 frames before next="<<count<<"\n";
                for(auto& frame:board->frames()) std::cout<<"TX "<<QByteArray(reinterpret_cast<const char*>(frame.data()),frame.size()).toHex().toStdString()<<"\n";
            }
            const auto backlog=net.getCardStats(0);
            check(backlog && backlog->saveQueueDepth>0,"tagged tail queued behind writer before STOP");
            // A partial trigger on the receiving side of the fence is not a complete A/B pair.
            for(int c=0;c<count;++c) packets(c,next,120,false,0,1);
            std::thread unblock([&]{QThread::msleep(120); release=true;});
            stops.append(stopRaw(false));unblock.join();QObject::disconnect(conn);
            w.onStartListenClicked();waitFor([&]{return !w.m_netController;},"writers finish before final oracle");
            if (args.contains("--scan-board") && !args.contains("--control-first")) {
                check(ctl.snapshot().state==paf8::ControllerState::Running,"no forced stop");
                board->advance(300000000);
                waitFor([&]{return ctl.snapshot().state==paf8::ControllerState::ConnectedIdle;},"board done");
                check(board->status().counts[7]==8002,"actual DAQ");
            }
            check(paimage::scan::drain(10000),"report drain");
            QDirIterator reports(root.path(),{"*_scandata.md"},QDir::Files,QDirIterator::Subdirectories);
            int sections=0;
            while (reports.hasNext()) {
                QFile f(reports.next());check(f.open(QIODevice::ReadOnly),"scan report read");
                const auto body=QString::fromUtf8(f.readAll());
                const bool revised=change && body.contains(" round=1 ");
                check(body.contains(revised?"选用通道 1-A、2-A":"选用通道 1-A、1-B"),"saved imaging mask not captured");
                if (change) {
                    check(body.contains(revised?"方向 逆时针":"方向 顺时针"),"round direction latch");
                    std::cout<<"S11 read "<<f.fileName().toStdString()<<" revised="<<revised<<"\n";
                }
                sections+=body.count("## 最终摘要");
            }
            check(sections==2,"two independently settled rounds");
            check(recorder->flush(),"writer evidence flush");
            const QDir out(root.path());QJsonArray files;int confirmed[2]{};
            const auto receiptPath=QDir(recorder->runDirectory()).filePath("events.jsonl");
            QFile events(receiptPath);check(events.open(QIODevice::ReadOnly),"read writer receipts");
            int settled[2]{};while(!events.atEnd()){
                const auto e=QJsonDocument::fromJson(events.readLine()).object();
                if(e.value("message").toString()!="save_request_settled")continue;
                const auto f=e.value("fields").toObject();int c=f.value("card").toInt(-1);
                if(c<0 || c>=count)continue;
                const int total=firstN+6;
                std::cout<<"expected="<<total<<" writer="<<QJsonDocument(f).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                check(f.value("admitted").toString().toInt()==total && f.value("confirmed").toString().toInt()==total &&
                      f.value("discarded").toString()=="0" && f.value("failed").toString()=="0" &&
                      f.value("rejected").toString()=="0" && !f.value("ioFault").toBool(true),"exact writer FIFO receipts");
                confirmed[c]=total;++settled[c];
            }
            for(int c=0;c<count;++c)for(int lane=0;lane<2;++lane){
                check(settled[c]==1,"one receipt per writer/card");
                QByteArray want,seen;QStringList paths;
                for(const auto& round:expected) for(const auto& col:round.column[c]) for(int k=0;k<samples;++k){
                    const qfloat16 amp(float(col.missing && k*8/payload==2?0:value(col.tag,c,lane,k)));
                    want.append(reinterpret_cast<const char*>(&amp),2);
                }
                QDirIterator it(out.path(),{QString("Card%1_Ch%2_oracle_*.dat").arg(c+1).arg(lane?"B":"A")},QDir::Files,QDirIterator::Subdirectories);
                while(it.hasNext())paths<<it.next();paths.sort();check(paths.size()>2,"pair rolled across files");
                for(const auto& path:paths){QFile f(path);check(f.open(QIODevice::ReadOnly),"paired stream");auto bytes=f.readAll();
                    check(bytes.size()>0 && bytes.size()<=3*samples*2,"bounded paired file size");seen+=bytes;
                    files.append(QJsonObject{{"path",out.relativeFilePath(path)},{"bytes",bytes.size()},{"sha256",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())}});}
                check(seen==want,"source-derived exact ordered lane bytes including late old-card tail, excluding post-STOP");
            }
            writeMarker(root,"raw-gate-evidence.json",{{"files",files},{"writerBacklogAtStop",backlog->saveQueueDepth},
                {"card0Pairs",confirmed[0]},{"card1Pairs",confirmed[1]},{"partialSource",missing},{"manual",manual},{"timeout",timeoutOnly}});
            std::cout<<"PASS raw gate "<<files.size()<<" split files, confirmed "<<confirmed[0]<<"/"<<confirmed[1]
                     <<", worker backlog observed "<<backlog->saveQueueDepth<<std::endl;return;
        }
        if (revisions) {
#include "mainwindow_overlap_revisions.inc"
        } else if (verifyImage) {
            expected.back().expectedL=logical;
            expected.back().variable=timeoutOnly;
            const auto firstRoundDir=expected.back().dir;
            const bool hold=imageEnd=="late-timeout" || imageEnd=="late-stop" || imageEnd=="late-video" || imageEnd=="change";
            const auto target=imageEnd=="over" || imageEnd=="under" ? 84 : imageEnd=="short" ? 76 : 80 + skip;
            if (imageEnd=="overlap-plus") {
                // Same P, different split. Only the raw projection is valid.
                w.ensureRingConfigDialog();
                auto& d=*w.m_ringConfigDialog;
                d.setAcquisitionParams(4,duration);
                widget<QSpinBox>(d,"ringTotalAlines")->setValue(84);
                widget<QSpinBox>(d,"ringScanOverlapAlines")->setValue(2);
                widget<QSpinBox>(d,"ringAlinesPerBlock")->setValue(3);
                QString error;
                check(!d.applyConfig(&error) && d.hasPendingMeasurementConfig() &&
                      net.physicalRoundSnapshot().policy.revision==w.m_acquisitionRoundPlan.acceptedRevision &&
                      w.m_acquisitionRoundPlan.overlapAlines==2 && w.m_acquisitionRoundPlan.logicalTriggers==86,
                      "live raw P=86 adopted (2,84) despite invalid imaging block");
                d.reject();
            }
            if (target != logical) {
                // Establish independent source and imaging ranges without
                // changing the already-accepted raw cadence.
                w.ensureRingConfigDialog();
                auto& d=*w.m_ringConfigDialog;
                d.setAcquisitionParams(4,duration);
                widget<QSpinBox>(d,"ringTotalAlines")->setValue(target);
                const auto raw=w.m_acquisitionRoundPlan;
                QString why;
                check(d.applyConfig(&why),"accept different valid image range");
                net.stageAcquisitionRoundPlan(raw);
            }
            w.m_chkRealtimeImaging->setChecked(true);
            waitFor([&]{return w.m_imagingServiceReady.load();},"real FBP service Ready");
            const bool pausedAtWorker=imageEnd=="gate-pre";
            const bool pausedAtSubmitted=imageEnd=="gate-post";
            if (hold || pausedAtSubmitted) w.m_testHoldRingTerminal=true;
            if (pausedAtWorker) w.m_testPauseInputTail.store(true);
            const bool overrunRace=imageEnd=="overrun-race";
            if (overrunRace) w.m_testPauseInputTail.store(true);
            const auto releasePause=std::shared_ptr<void>(nullptr,[&w](void*){w.m_testPauseInputTail.store(false);});
            if (skip) {
                check(w.m_ringImagingTriggerLimit==86 && w.m_expectedImageBlocks==20,"frozen P and R/B");
                if (imageEnd=="overlap-plus")
                    check(w.m_ringConfigDialog->hasPendingMeasurementConfig() &&
                          w.m_imagingController->ringScanOverlapAlines()==6 &&
                          w.m_imagingController->ringConfig().alinesPerFrame==80,"old image split stays active");
                w.show();
                widget<QTabWidget>(w,"tabWidget")->setCurrentIndex(0);
                w.m_plotsFrequency[0][0]->graph(0)->data()->clear();
                w.m_plotsSpectrum[0][0]->graph(0)->data()->clear();
            }
            next=120;
            prefix(next);
            const int scans=skip ? logical+(imageEnd=="overlap-minus" ? -1 : imageEnd=="overlap-plus" ? 1 : 0) :
                      imageEnd=="long" ? 390 : imageEnd=="stop" || imageEnd=="wait" ||
                      imageEnd=="over" || overrunRace ? 84 : 80;
            for (int j=0;j<scans;++j) {
                if (imageEnd=="gap" && j==76) w.m_imagingBypass->setServiceReady(false);
                emitTrigger(next++,true);
                if (imageEnd=="long" || j<target) pump(17);
                if (skip && j==skip-1) {
                    waitFor([&] {
                        w.m_forceRefreshOnce=true;
                        w.onDisplayRefresh();
                        return w.m_plotsFrequency[0][0]->graph(0)->dataCount()>0 &&
                               w.m_plotsSpectrum[0][0]->graph(0)->dataCount()>0;
                    },"prefix updates real waveform and FFT");
                    check(!w.m_imagingBypass->snapshot().blocksSubmitted,"prefix produced a block");
                    w.hide();
                }
            }
            if (overrunRace) {
                waitFor([&]{return w.m_testInputTailPaused.load() &&
                    net.physicalRoundSnapshot().currentLogicalDistinctCount==84;},
                    "receiver passed L+1 while imaging has not consumed the last block");
                check(w.m_imagingBypass->snapshot().blocksSubmitted==19,
                      "exactly first 19 of 20 blocks have reached the service");
                w.m_testPauseInputTail.store(false);
            }
            const auto finished=[&] {
                const QDir files(QDir(firstRoundDir).filePath("recon_png"));
                return files.entryList({"*_session*_round0_frame*.png"},QDir::Files).size();
            };
            if (skip) {
                if (scans>=logical) {
                    waitFor([&]{return finished()==2 &&
                        w.m_roundUi.snapshot().reconProgressState==paimage::RingReconProgressState::Complete;},
                        "FBP endsInput drains and binds PNG at P");
                    if (imageEnd=="overlap-plus") {
                        const auto text=w.m_lblImagingStatus->text();
                        check(text.contains("新成像配置未生效") && text.contains("当前单圈 80，重叠 6") &&
                              widget<QLabel>(*w.m_imagingDisplayWindow,"ringImagingStatus")->text()==text,
                              "main and popup status must identify the still-active imaging split");
                    }
                    const auto ui=w.m_roundUi.snapshot();
                    check(ui.previewGateClosed==(scans>logical) && ui.reconProgress.pendingRows==0 &&
                          ui.reconProgress.accumulated==20,"P/P+1 gate and FBP tail");
                }
                waitFor([&]{return net.physicalRoundSnapshot().timeoutBoundaryResets==1;},"overlap physical timeout");
                if (scans<logical) check(!finished() &&
                    w.m_roundUi.snapshot().reconProgressState!=paimage::RingReconProgressState::Complete,
                    "P-1 cannot complete");
                std::cout<<"PASS prefix waveform + FFT, S=6 R=80 P=86 scans="<<scans<<" then timeout"<<std::endl;
            }
            if (pausedAtWorker || pausedAtSubmitted) {
                if (pausedAtWorker) waitFor([&]{return w.m_testInputTailPaused.load() &&
                    w.m_imagingBypass->snapshot().blocksSubmitted==19;},"worker accepted last group before submit");
                else waitFor([&]{return bool(w.m_testReleaseRingTerminal);},"submitted terminal held before GUI delivery");
                stops.append(stopRaw(false));
                if (pausedAtWorker) w.m_testPauseInputTail.store(false);
                else std::exchange(w.m_testReleaseRingTerminal,{})();
                if (pausedAtSubmitted) waitFor([&]{return finished()==2;},"submitted old-session terminal pair");
                else pump(2350); // existing recorder grace; no synthetic last frame
                const QDir png(QDir(firstRoundDir).filePath("recon_png"));
                const int mp4=png.entryList({"*.mp4"},QDir::Files).size();
                check(finished()==(pausedAtWorker?0:2),"unchanged source-fence/terminal verdict");
                const auto blocks=w.m_imagingBypass->snapshot().blocksSubmitted;
                const auto seen=finished();
                w.onStartListenClicked();
                waitFor([&]{return !w.m_netController;},"probe listener closed");
                recorder->flush();
                writeMarker(root,"gate-evidence.json",{{"stage",imageEnd},{"blocksAtRelease",int(blocks)},
                    {"completePng",seen},{"mp4",mp4},{"rawSession",QString::number(session)}});
                std::cout<<"PASS "<<imageEnd.toStdString()<<" blocks="<<blocks<<" terminalPng="<<seen
                         <<" mp4="<<mp4<<std::endl;
                return;
            }
            if (hold) waitFor([&]{return bool(w.m_testReleaseRingTerminal);},"GPU terminal protected before GUI delivery");
            if (imageEnd=="wait" || imageEnd=="gap" || imageEnd=="late-timeout") {
                waitFor([&]{return net.physicalRoundSnapshot().timeoutBoundaryResets==1;},
                        "old physical Timeout follows last trigger");
            }
            if (imageEnd=="exact" || imageEnd=="long" || overrunRace) {
                waitFor([&]{return finished()==2;},"PNG arrives without L+1, Count, Timeout or STOP");
                waitFor([&]{QDirIterator it(firstRoundDir,{"*.mp4"},QDir::Files,QDirIterator::Subdirectories);
                    int n=0; while(it.hasNext()){it.next();if(it.fileInfo().size()>0)++n;} return n==2;},
                    "two MP4 tracks close without waiting for STOP or idle limit");
                check(net.physicalRoundSnapshot().roundGeneration==0,
                      "ending the image range does not close the physical round");
            }
            stops.append(stopRaw(false));
            if (imageEnd=="change") {
                const auto oldRequest=autoRequest;
                widget<QLineEdit>(w,"edtFileSuffix")->setText("changed_after_end");
                newSession=startRaw(alines,controls,timeoutOnly,count);
                waitFor([&]{return net.autoSaveEnabled() && net.autoSaveRequestId()!=oldRequest;},
                        "new writer request/target published before old GPU result");
            }
            if (imageEnd=="late-video") pump(2300);
            if (hold) {
                check(finished()==0,"test really held complete notification");
                auto release=std::exchange(w.m_testReleaseRingTerminal,{});
                release();
            }
            const bool full=imageEnd!="under" && imageEnd!="gap" && imageEnd!="overlap-minus";
            if (full) waitFor([&]{return finished()==2;},"exactly two matching complete PNGs");
            const QDir png(QDir(firstRoundDir).filePath("recon_png"));
            if (imageEnd=="gap" || imageEnd=="overlap-minus")
                waitFor([&]{return png.entryList({"*.png"},QDir::Files).size()==2;},
                                        "true Timeout fallback PNGs finish asynchronous writes");
            pump(250);
            if (imageEnd=="video-off") check(png.entryList({"*.mp4"},QDir::Files).empty(),"video-off still permits PNG");
            if (imageEnd=="gap" || imageEnd=="exact" || imageEnd=="long" || overrunRace) waitFor([&] {
                if (!recorder->flush()) return false;
                QFile events(QDir(recorder->runDirectory()).filePath("events.jsonl"));
                if (!events.open(QIODevice::ReadOnly)) return false;
                bool admitted=false, rawEdge=false;
                while (!events.atEnd()) {
                    const auto e=QJsonDocument::fromJson(events.readLine()).object();
                    const auto msg=e.value("message").toString();
                    const auto f=e.value("fields").toObject();
                    if (f.value("roundGeneration").toString()!="0") continue;
                    if (msg=="ring_input_edge" && f.value("rawImageTargetSeen").toBool()) rawEdge=true;
                    if (msg=="ring_image_input_admitted_end") admitted=true;
                    if (msg=="ring_video_saved" || msg=="ring_video_partial") {
                        check(rawEdge,"both end paths observe the raw target");
                        const auto reason=f.value("cutoffReason").toString();
                        check(imageEnd=="gap" ? !admitted && !f.value("terminal").toBool() && reason=="timeout_boundary" :
                              admitted && f.value("terminal").toBool() && reason=="imaging_range_end",
                              "normal video cutoff relies on admitted end; missing block uses physical Timeout");
                        return true;
                    }
                }
                return false;
            },"recorder cutoff receipt persisted");
            const auto pairs=png.entryList({"*.png"},QDir::Files);
            check(pairs.size()==(imageEnd=="under" ? 0 : 2) &&
                  (full ? finished()==2 : finished()==0),
                  "no duplicate Timeout preview, and incomplete never marked complete");
            for (const auto& name:pairs)
                check(name.contains("oracle") && !QImage(png.filePath(name)).isNull(),"PNG identity and real decoding");
        } else if (!hot.isEmpty()) {
            const auto apply=[&](int l,int k,bool disable,double timeout) {
                w.ensureRingConfigDialog();
                auto& dialog=*w.m_ringConfigDialog;
                widget<QSpinBox>(dialog,"ringTotalAlines")->setValue(l*count);
                widget<QSpinBox>(dialog,"ringStartupControls")->setValue(k);
                widget<QCheckBox>(dialog,"ringDisableCountBoundary")->setChecked(disable);
                widget<QDoubleSpinBox>(dialog,"ringTimeoutResetSec")->setValue(timeout);
                QString err;
                check(dialog.applyConfig(&err),"hot Apply succeeds through dialog");
                check(!first.commandAvailable() && !second->commandAvailable(),
                      "hot Apply sends neither CONFIG/START nor STOP");
                return w.m_acquisitionRoundPlan.acceptedRevision;
            };
            expected.back().expectedL=logical;
            expected.back().variable=timeoutOnly;
            if (hot=="unbounded" || hot=="idle") {
                prefix(next);
                for (int i=0;i<4;++i) emitTrigger(next++,true);
                const auto rev=apply(4,3,false,0.10);
                if (hot=="unbounded") {
                    for (int i=0;i<8;++i) emitTrigger(next++,true);
                    pump(210);
                    auto s=net.physicalRoundSnapshot();
                    check(s.currentLogicalDistinctCount==12 && s.roundGeneration==0 &&
                          s.latestPolicyRevision==rev && s.policy.revision!=rev &&
                          !s.countBoundaryResets && !s.timeoutBoundaryResets,
                          "new Count/Timeout does not synthesize a boundary");
                } else {
                    const auto still=net.physicalRoundSnapshot();
                    check(still.roundGeneration==0 && still.timeoutResetSec==0.4 &&
                          still.latestPolicyRevision==rev && still.policy.revision!=rev,
                          "old timer remains authoritative");
                    waitFor([&]{return net.physicalRoundSnapshot().roundGeneration==1;},
                            "production watermark creates the old Timeout");
                    const auto rev2=apply(4,0,false,0);
                    enter(session,1);
                    expected.back().expectedL=4;
                    for (int i=0;i<4;++i) emitTrigger(next++,true);
                    const auto s=net.physicalRoundSnapshot();
                    check(s.roundGeneration==2 && s.policy.revision==rev2 &&
                          s.timeoutBoundaryResets==1 && s.countBoundaryResets==1,
                          "empty window Apply replaces pending Timeout policy; new Count closes");
                }
            } else {
                const bool reverse=hot=="reverse";
                const int firstControl=controls>0 ? 1 : 0;
                if (firstControl) emitTrigger(next++,false);
                auto rev=quint64(0);
                if (hot=="control") {
                    waitFor([&]{return net.physicalRoundSnapshot().currentPhysicalDistinctCount==1;},
                            "first old control definitely classified");
                    rev=apply(4,0,false,0);
                    const auto s=net.physicalRoundSnapshot();
                    check(s.currentLogicalDistinctCount==0 && s.currentStartupFilteredCount==1 &&
                          s.startupFilterTriggerCount==3 && s.latestPolicyRevision==rev,
                          "first K control fixes old policy at n=0");
                }
                for(int i=firstControl;i<controls;++i) emitTrigger(next++,false);
                for (int i=0;i<5;++i) emitTrigger(next++,true);
                if (!rev) rev=apply(4,reverse?3:0,false,0);
                auto s=net.physicalRoundSnapshot();
                check(s.roundGeneration==0 && s.currentLogicalDistinctCount==5 &&
                      s.configuredLogicalTriggersPerRound==8 && s.latestPolicyRevision==rev &&
                      s.policy.revision!=rev,"same round still has old L/K");
                for(int i=5;i<7;++i) emitTrigger(next++,true);
                const int last=next++, oldTag=++tag;
                for(auto& lane:expected.back().column) lane.push_back({oldTag,false});
                packets(1,last,oldTag,false,0,1);
                packets(0,last,oldTag,false);
                waitFor([&]{return net.physicalRoundSnapshot().roundGeneration==1;},
                        "old Count emitted with card 1 final column still incomplete");
                if (hot=="empty") {
                    apply(8,1,false,0);
                    rev=apply(4,0,false,0);
                }
                enter(session,1);
                expected.back().expectedL=4;
                const int firstNew=next++, newTag=++tag;
                if (!reverse) for(auto& lane:expected.back().column) lane.push_back({newTag,false});
                packets(0,firstNew,newTag,false);
                waitFor([&]{return net.physicalRoundSnapshot().currentPhysicalDistinctCount==1;},
                        "new first distinct has adopted policy before slow old card");
                s=net.physicalRoundSnapshot();
                check(s.policy.revision==rev && s.configuredLogicalTriggersPerRound==4 &&
                      s.startupFilterTriggerCount==quint64(reverse?3:0),
                      "first classified trigger pins the new L/K");
                const auto afterFirst=reverse ? apply(8,0,true,0) : rev;
                packets(1,last,oldTag,false,1);
                packets(1,firstNew,newTag,false);
                pump(18);
                if (reverse) for (int k=1;k<3;++k) emitTrigger(next++,false, false, false, true);
                for(int i=reverse?0:1;i<4;++i) emitTrigger(next++,true);
                s=net.physicalRoundSnapshot();
                check(s.roundGeneration==2 && s.countBoundaryResets==2 &&
                      s.policy.revision==afterFirst,"no duplicate reset; post-first Apply waits one full round");
            }
            stops.append(stopRaw(true));
        } else
#endif
        {
        quint64 oldAccepted=0, oldRevision=0;
        int sentFirst=0;
#ifndef PAE_RAW_REPLAY_BASELINE
        if (switchImage) {
            w.m_chkRealtimeImaging->setChecked(true);
            waitFor([&]{return w.m_imagingServiceReady.load();},"initial real imaging service ready");
            oldRevision=w.m_preparedImageRevision;
        }
#endif
        prefix(next);
#ifndef PAE_RAW_REPLAY_BASELINE
        if(switchImage) {
            for(;sentFirst<8;++sentFirst) emitTrigger(next++,true);
            waitFor([&]{return w.m_imagingBypass->snapshot().blocksSubmitted>=2 &&
                w.m_ringVideoRecorder && w.m_ringVideoRecorder->openInstance({session,0});},
                "initial image revision and its recorder received data");
            oldAccepted=w.m_imagingBypass->snapshot().accepted;
            w.m_chkRealtimeImaging->setChecked(false);
            waitFor([&]{return !w.m_imagingController->hasActiveService();},"old image revision stops only imaging");
            const auto before=net.physicalRoundSnapshot();
            w.ensureRingConfigDialog();
            auto& dialog=*w.m_ringConfigDialog;
            auto* total=widget<QSpinBox>(dialog,"ringTotalAlines");
            // Change both total A-lines and selected channel count without touching measurement.
            const int imageChannels=2*count;
            total->setValue(imageLogical*imageChannels);
            for(int c=0;c<8;++c)
                widget<QCheckBox>(dialog,qPrintable(QString("ringChannel%1").arg(c)))->setChecked(c<imageChannels);
            QString err;
            widget<QDoubleSpinBox>(dialog,"ringFrontendLpCutoffMHz")->setValue(42);
            check(dialog.applyConfig(&err),"applied changed A/C during the same measurement");
            w.m_chkRealtimeImaging->setChecked(true);
            waitFor([&]{return w.m_imagingServiceReady.load();},"real replacement imaging service ready");
            const auto now=net.physicalRoundSnapshot();
            const std::lock_guard<std::mutex> gate(w.m_ringAssemblerMutex);
            check(now.measurementSession==before.measurementSession && now.roundGeneration==before.roundGeneration &&
                  now.currentLogicalDistinctCount==before.currentLogicalDistinctCount &&
                  !w.m_ringReadyFromRound.valid() && net.isSaving() &&
                  w.m_preparedImageRevision>oldRevision && net.frontendFilterConfig().lpCutoffMhz==42 &&
                   w.m_imagingController->ringConfig().enabledChannelCount==imageChannels &&
                   w.m_imagingController->ringConfig().alinesPerFrame==imageLogical*imageChannels &&
                   !first.commandAvailable() && (!two || !second->commandAvailable()),
                  "new filter revision is armed without admitting the old-round suffix");
        }
#endif
        const int firstCount=timeoutOnly?logical+(applyNow?4:2):logical;
        for(int i=sentFirst;i<firstCount;++i)
            emitTrigger(next++,true,missing && i==3,two && i==firstCount-1,i==1);
#ifndef PAE_RAW_REPLAY_BASELINE
        if(switchImage) check(w.m_imagingBypass->snapshot().accepted==oldAccepted,
                              "no old-round suffix in replacement service");
#endif
        if(timeoutOnly)
            waitFor([&]{return net.physicalRoundSnapshot().roundGeneration==1;},"source idle boundary");
        enter(session,1);
        prefix(next);
        const int secondRoundCount=switchImage ? imageLogical : logical;
        for(int i=0;i<secondRoundCount;++i) {
            emitTrigger(next++,true,false,two && i==secondRoundCount-1);
#ifndef PAE_RAW_REPLAY_BASELINE
            if(switchImage && !shorterImage && i==7) {
                waitFor([&]{return w.m_roundUi.snapshot().reconProgress.received>=1 &&
                    w.m_imagingBypass->snapshot().blocksSubmitted>=4 &&
                    w.m_ringVideoRecorder && w.m_ringVideoRecorder->openInstance({session,1});},
                    "real next-round service and recorder receive replacement selection");
                auto stale=std::make_shared<TriggerGroup>();
                stale->normalizationApplied=true; stale->physicalDecision=paimage::PhysicalTriggerDecision::LogicalScan;
                stale->measurementSession=session; stale->roundGeneration=1;
                stale->frontendFilterRevision=oldRevision; stale->sampleCount=samples;
                check(w.ringFeedSink(stale,true)==ImagingSubmitResult::ServiceNotReady,
                      "old filter revision rejected even with current source identity");
                const auto instance=w.m_ringVideoRecorder->openInstance({session,1});
                const auto before=net.physicalRoundSnapshot();
                if (two) {
                    // Card 0 receives the STOP; card 1 does not. A tagged
                    // trigger reaches the still-active raw input before the
                    // local failure returns, without dispatching GUI events.
                    net.failNextPaimageStopForTest(1,[&]{
                        const int id=++tag, number=next++;
                        for(int c=0;c<count;++c) {
                            packets(c,number,id,false);
                            expected.back().column[c].push_back({id,false});
                        }
                        for(int attempt=0;attempt<200;++attempt) {
                            if(net.physicalRoundSnapshot().currentLogicalDistinctCount>
                               before.currentLogicalDistinctCount) return;
                            QThread::msleep(2);
                        }
                    });
                    ++i; // this logical scan is already on the wire
                } else {
                    net.failNextPaimageStopForTest();
                }
                w.onStartMeasureClicked();
                if(two) {
                    cards[0]->expectCommand(paimage::stopCommand());
                    check(!cards[1]->commandAvailable() &&
                          net.physicalRoundSnapshot().currentLogicalDistinctCount==
                              before.currentLogicalDistinctCount+1 &&
                          widget<QTextEdit>(w,"txtLog")->toPlainText().contains(
                              QStringLiteral("部分 STOP 命令未发送，设备状态未确认")),
                          "same local session accepts the in-flight raw sample despite a mixed STOP");
                }
                check(w.m_isMeasuring && net.isSaving() && net.activeAcquisitionSource() &&
                      net.physicalRoundSnapshot().measurementSession==session &&
                      net.physicalRoundSnapshot().roundGeneration==before.roundGeneration &&
                      w.m_ringVideoRecorder->openInstance({session,1})==instance,
                      "STOP send failure restores the same raw and recorder instance");
            }
#endif
        }
#ifndef PAE_RAW_REPLAY_BASELINE
        if(switchImage) {
            waitFor([&]{
                const auto state=w.m_roundUi.snapshot();
                return state.previewRound==paimage::RoundIdentity{session,1} &&
                    state.reconProgress.accumulated==imageLogical/4 &&
                    state.reconProgressState==paimage::RingReconProgressState::Complete &&
                    w.m_imagingDisplayWindow && w.m_imagingDisplayWindow->isVisible() &&
                    widget<QLabel>(*w.m_imagingDisplayWindow,"ringImagingStatus")->text()==
                        QStringLiteral("本轮重建完成 · %1 / %1 块").arg(imageLogical/4);},
                    "real next-round GPU receipt and popup complete after STOP failure");
            check(w.m_imagingBypass->snapshot().accepted==oldAccepted+quint64(imageLogical*count),
                  "matched exact selected slot admits only the new round");
            const auto eventFile=QDir(recorder->runDirectory()).filePath("events.jsonl");
            if (!shorterImage) waitFor([&] {
                if (!recorder->flush()) return false;
                QFile file(eventFile);
                if (!file.open(QIODevice::ReadOnly)) return false;
                while (!file.atEnd()) {
                    const auto row=QJsonDocument::fromJson(file.readLine()).object();
                    const auto fields=row.value("fields").toObject();
                    if (row.value("message").toString().startsWith("ring_video_") &&
                        fields.value("measurementSession").toString()==QString::number(session) &&
                        fields.value("roundGeneration").toString()=="1" &&
                        fields.value("terminal").toBool() && fields.value("result").toString()!="failed")
                        return true;
                }
                return false;
            }, "matching real terminal reached the new recorder before explicit imaging OFF");
            w.m_chkRealtimeImaging->setChecked(false);
            waitFor([&]{return !w.m_imagingController->hasActiveService();},"independent imaging unsubscribe");
            check(w.m_isMeasuring && net.isSaving(),"imaging OFF leaves raw and writer untouched");
            w.m_cmbImagingMode->setCurrentIndex(0);
            check(w.m_isMeasuring && net.isSaving() && net.autoSaveRequestId()==autoRequest &&
                  widget<QCheckBox>(w,"chkAutoSave")->isChecked() && widget<QCheckBox>(w,"chkAutoSave")->isEnabled(),
                  "image view change cannot stop or hide an active raw save request");
            w.m_cmbImagingMode->setCurrentIndex(1);
            auto& dialog=*w.m_ringConfigDialog;
            widget<QSpinBox>(dialog,"ringTotalAlines")->setValue(alines/2);
            widget<QSpinBox>(dialog,"ringStartupControls")->setValue(3);
            widget<QCheckBox>(dialog,"ringDisableCountBoundary")->setChecked(!timeoutOnly);
            QString error;
            check(dialog.applyConfig(&error) &&
                  w.m_acquisitionRoundPlan.logicalTriggers==logical/4 &&
                  w.m_acquisitionRoundPlan.startupControls==3 &&
                  w.m_acquisitionRoundPlan.disableCount!=timeoutOnly &&
                  net.physicalRoundSnapshot().latestPolicyRevision==w.m_acquisitionRoundPlan.acceptedRevision,
                  "ordinary Apply accepted by the source without restarting the measurement");
        }
#endif
        if(timeoutOnly)
            waitFor([&]{return net.physicalRoundSnapshot().roundGeneration==2;},"second source idle boundary");
        enter(session,2);
        if (switchImage) {for(int i=0;i<3;++i) emitTrigger(next++,false);}
        else prefix(next);
        for(int i=0;i<3;++i) emitTrigger(next++,true);
        stops.append(stopRaw(!rapid && !switchImage));
        newSession=startRaw(switchImage?alines/2:alines,switchImage?3:controls,
                                      switchImage?!timeoutOnly:timeoutOnly,
                                      switchImage?2*count:count);
        check(newSession>session,"same listener takes latest accepted cadence on restart");
        enter(newSession,0);
        if (!manual) check(QFileInfo(expected.back().dir).fileName().toInt()>
                  QFileInfo(expected[expected.size()-2].dir).fileName().toInt(),
              "explicit next-session request owns a fresh unused directory");
        next=100;
        if (switchImage) {for(int i=0;i<3;++i) emitTrigger(next++,false);}
        else prefix(next);
        const int finalScans=switchImage && !timeoutOnly ? 12 : 3;
        for(int i=0;i<finalScans;++i) emitTrigger(next++,true);
        stops.append(stopRaw(!switchImage));
        }
        w.onStartListenClicked();
        waitFor([&]{return !w.m_isListening && !w.m_netController;},"listener closed and writer drained");
        if(switchImage && !shorterImage) {
            auto videos=[&]{QDirIterator it(root.path(), {"*.mp4"}, QDir::Files,QDirIterator::Subdirectories);
                int n=0; while(it.hasNext()){it.next(); if(it.fileInfo().size()>0) ++n;} return n;};
            waitFor([&]{return videos()==4;},"old partial and replacement round each own a video pair");
        }

        QJsonArray proof;
        QSet<QString> accounted;
        const auto receiptPath=QDir(recorder->runDirectory()).filePath("events.jsonl");
        const auto receipts=[&] {
            QJsonArray out;
            QFile file(receiptPath);
            if(!file.open(QIODevice::ReadOnly)) return out;
            while(!file.atEnd()) {
                const auto row=QJsonDocument::fromJson(file.readLine()).object();
                if(row.value("message").toString()=="raw_save_audit" ||
                   row.value("message").toString()=="save_request_settled")
                    out.append(row);
            }
            return out;
        };
        int receiptCount=0;
        waitFor([&] {
            check(recorder->flush(),"diagnostic write receipt");
            receiptCount=0;
            for(const auto& item:receipts())
                if(item.toObject().value("message").toString()=="save_request_settled") ++receiptCount;
            return receiptCount>=count*starts;
        }, "actual writer settlement receipts persisted");
        const auto audit=receipts();
        if (switchImage) {
            bool completedOnNewMask=false, oldVideo=false, newVideo=false, mixedStop=false;
            QFile file(receiptPath);
            check(file.open(QIODevice::ReadOnly),"image settlements written to diagnostic log");
            while(!file.atEnd()) {
                const auto row=QJsonDocument::fromJson(file.readLine()).object();
                const auto fields=row.value("fields").toObject();
                if(row.value("message").toString()=="ring_fbp_progress" &&
                   fields.value("round_generation").toString()=="1" && fields.value("coverage_verified").toBool() &&
                   fields.value("accumulated").toInt()==imageLogical/4) {
                    const auto lines=fields.value("rows_by_channel").toArray();
                    completedOnNewMask=lines.size()==2*count;
                    for (int ch=0; completedOnNewMask && ch<lines.size(); ++ch) {
                        const auto lane=lines[ch].toArray();
                        completedOnNewMask=lane.size()==3 && lane[0].toInt()==ch &&
                            lane[1].toInt()==imageLogical/2 && lane[2].toInt()==imageLogical/2;
                    }
                }
                if (row.value("message").toString()=="measurement_stop_failed" &&
                    fields.value("traceSession").toString()==QString::number(session)) {
                    const auto sends=fields.value("localSends").toArray();
                    mixedStop=fields.value("sentCards").toInt()==1 && sends.size()==2 &&
                        sends[0].toObject().value("sent").toBool() && !sends[1].toObject().value("sent").toBool(true) &&
                        !fields.value("hardwareStopConfirmed").toBool(true);
                }
                if(row.value("message").toString().startsWith("ring_video_") &&
                   fields.value("measurementSession").toString()==QString::number(session)) {
                    const auto round=fields.value("roundGeneration").toString();
                    if(round=="0") oldVideo=!fields.value("terminal").toBool(true);
                    if(round=="1") newVideo=fields.value("terminal").toBool(false);
                }
            }
            check(completedOnNewMask,"GPU settlement verifies the new channels and all expected rows");
            if (!shorterImage) check(oldVideo && newVideo,"old video cannot inherit terminal");
            if (two && !shorterImage) check(mixedStop,"persist exact per-card STOP results without claiming device confirmation");
        }
        QMap<quint64,QString> requestBySession;
        QMap<QString,std::array<int,2>> requestTotals;
        std::array<int,2> totals{};
        for(std::size_t i=0;i<expected.size();++i) {
            const auto& round=expected[i];
            const QString name=QFileInfo(round.dir).fileName();
            for(int c=0;c<count;++c) {
                const auto& cols=round.column[c];
                totals[c]+=int(cols.size());
                int incomplete=0; for(const auto& col:cols) incomplete+=col.missing;
                QJsonObject receipt;
                for(const auto& item:audit) {
                    const auto row=item.toObject();
                    const auto f=row.value("fields").toObject();
                    if(row.value("message").toString()=="raw_save_audit" && f.value("phase").toString()=="round" &&
                       f.value("traceSession").toString()==QString::number(round.session) &&
                       f.value("round").toString()==QString::number(round.round) && f.value("card").toInt(-1)==c) {
                        check(receipt.isEmpty(),"exactly one round audit per source card");
                        receipt=f;
                    }
                }
                std::cout<<"expected="<<cols.size()<<" incomplete="<<incomplete<<" audit="
                         <<QJsonDocument(receipt).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                check(!receipt.isEmpty() && receipt.value("admitted").toString().toInt()==int(cols.size()) &&
                      receipt.value("pairedConfirmed").toString().toInt()==int(cols.size()) &&
                      !receipt.value("ioFault").toBool(true) &&
                      receipt.value("sourceIncomplete").toString().toInt()==incomplete,
                      "matching source receipt reports paired writes and input loss separately");
                if (round.expectedL>=0)
                    check(receipt.value("expected").toString().toInt()==(round.variable?0:round.expectedL) &&
                          receipt.value("variable").isBool() && receipt.value("variable").toBool()==round.variable,
                          "raw audit agrees with its owning round policy even on slow card");
                auto& writerRequest=requestBySession[round.session];
                if(writerRequest.isEmpty()) {
                    const auto id=receipt.value("requestId").toString();
                    check(!requestTotals.contains(id),"new measurement uses an explicit new writer request");
                    writerRequest=id;
                }
                requestTotals[writerRequest][c]+=int(cols.size());
                check(!writerRequest.isEmpty() && receipt.value("requestId").toString()==writerRequest &&
                      !receipt.value("captureId").toString().isEmpty(),"round source capture/writer request");
                for(int lane=0;lane<2;++lane) {
                    const QString fileName=QString(args.contains("--fpga-faults") ?
                        "Card%1_Ch%2_test01_%3.dat" : "Card%1_Ch%2_oracle_%3.dat").arg(c+1).arg(lane ? "B" : "A")
                        .arg(round.fileSequence,3,10,QChar('0'));
                    const QString relative=name+"/"+fileName;
                    QFile bytes(root.filePath(relative));
                    check(bytes.open(QIODevice::ReadOnly),"expected source card and lane file");
                    const QByteArray got=bytes.readAll();
                    QByteArray want(int(cols.size())*samples*2,'\0');
                    for(std::size_t t=0;t<cols.size();++t)
                        for(int n=0;n<samples;++n) {
                            const bool erased=cols[t].missing && (n*8/payload)==2;
                            const qfloat16 sample(float(erased ? 0 : value(cols[t].tag,c,lane,n)));
                            std::memcpy(want.data()+(t*samples+n)*2,&sample,2);
                        }
                    if(got!=want) std::cerr << "byte mismatch " << relative.toStdString() <<
                        " actual=" << got.size() << " expected=" << want.size() << '\n';
                    check(got==want,"both lanes match every expected half-float bit in source trigger order");
                    accounted.insert(relative);
                    QJsonArray ids;for(const auto& col:cols) ids.append(col.tag);
                    proof.append(QJsonObject{{"sessionOrder",round.session==session ? 0 : round.session==newSession ? 1 : 2},
                        {"round",QString::number(round.round)},{"card",c},{"lane",lane},{"dir",name},
                        {"fileSequence",round.fileSequence},{"ids",ids},{"confirmed",int(cols.size())},{"sourceIncomplete",incomplete},
                        {"sha256",QString::fromLatin1(QCryptographicHash::hash(got,QCryptographicHash::Sha256).toHex())}});
                }
            }
        }
        for(auto it=requestTotals.cbegin();it!=requestTotals.cend();++it) for(int c=0;c<count;++c) {
            const auto& writerRequest=it.key();
            int n=0;
            for(const auto& item:audit) {
                const auto row=item.toObject();
                const auto f=row.value("fields").toObject();
                if(row.value("message").toString()!="save_request_settled" ||
                   f.value("requestId").toString()!=writerRequest || f.value("card").toInt(-1)!=c) continue;
                check(f.value("confirmed").toString().toInt()==it.value()[c] &&
                      f.value("discarded").toString()=="0" && f.value("failed").toString()=="0" &&
                      !f.value("ioFault").toBool(true),"final pair receipt settles only its own bytes");
                ++n;
            }
            check(n==1,"single final request receipt per card");
        }
        QDirIterator files(root.path(),{"*.dat"},QDir::Files,QDirIterator::Subdirectories);
        while(files.hasNext()) check(accounted.remove(root.relativeFilePath(files.next())),
            "unexpected lane, directory, late fragment, or post-STOP write");
        check(accounted.isEmpty(),"no missing actual output");
        writeMarker(root,"oracle.json",{{"files",proof},{"stops",stops},{"controlSlots",controls},
            {"logicalPreset",logical},{"cards",count},{"timeoutOnly",timeoutOnly},
            {"autoRequest",QString::number(autoRequest)},{"writerRequest",requestBySession.value(session)},
            {"program",QString::fromLatin1(PAIMAGE_GIT_SHA)}});
        QFile::remove(paimageSettingsPath());
        std::cout<<"PASS raw oracle "<<root.path().toStdString()<<": "<<proof.size()<<" exact lane files; "
                 <<totals[0]<<"/"<<totals[1]<<" confirmed pairs, preset "<<logical<<", K="<<controls<<'\n';
    }
