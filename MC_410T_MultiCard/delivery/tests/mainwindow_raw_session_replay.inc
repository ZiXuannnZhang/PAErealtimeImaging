    // Shared fixture: compile this same entry against the pinned baseline with
    // PAE_RAW_REPLAY_BASELINE, then compare the paired UTF-free byte streams
    // and the independently asserted order/directory/audit receipts.
    static void rawSessionReplay(const QStringList& args) {
        const auto setting = [&](const QString& flag, const QString& fallback = {}) {
            const int index = args.indexOf(flag);
            return index >= 0 && index + 1 < args.size() ? args.at(index+1) : fallback;
        };
        const int controls = setting("--controls", "1").toInt();
        const bool timeoutOnly = args.contains("--timeout");
        const bool two = args.contains("--two-cards");
        const bool missing = args.contains("--missing-packet");
        const bool switchImage = args.contains("--switch-image");
        const bool shorterImage = args.contains("--short-image");
        const bool rapid = args.contains("--rapid");
        const QString applyAt = setting("--apply-at");
        const bool applyNow = applyAt == "pre" || applyAt == "listen" || applyAt == "image-fail";
        const bool applyNext = applyAt == "pending" || applyAt == "running";
        const int count = two ? 2 : 1;
        const int logical = switchImage ? 16 : 8;
        const int alines = logical * count;
        const int imageLogical = shorterImage ? logical-4 : logical;
        const double timeoutSec = switchImage ? 7.0 : 0.4;
        constexpr int samples = 1000, duration = 4*samples, payload = 1440, delay = 1000;
        check(controls >= 0 && controls <= 3 && (!missing || two), "valid raw replay flags");
        QTemporaryDir temp;
        const QString rootName=setting("--output",temp.path());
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
        RoundPolicySettings::save(prefs,{quint64(controls),applyNow ? !timeoutOnly : timeoutOnly});
        prefs.beginGroup("RingConfigDialog/Defaults");
        prefs.setValue("totalAlines",alines); prefs.setValue("timeoutResetSec",timeoutSec);
        prefs.setValue("block",4); prefs.setValue("fovMm",4); prefs.setValue("gridMm",0.1);
        prefs.setValue("exactFbpEnabled",true); prefs.setValue("ringVideoEnabled",switchImage);
        prefs.setValue("ringVideoResolution",640);
        for(int c=0;c<8;++c) prefs.setValue(QString("ch%1").arg(c),c<count);
        prefs.endGroup(); prefs.sync();
        LoopbackCard first("127.0.0.2");
        std::unique_ptr<LoopbackCard> second;
        if(two) second=std::make_unique<LoopbackCard>("127.0.0.3");
        LoopbackCard* cards[]={&first,second.get()};
        MainWindow w;
        w.m_localBindIP="127.0.0.1"; w.m_bitsPerChannel=32; w.m_sampleIntervalNs=4;
        w.m_cmbImagingMode->setCurrentIndex(1);
        widget<QLineEdit>(w,"edtDataTime")->setText(QString::number(duration));
        widget<QLineEdit>(w,"edtADelay")->setText(QString::number(delay));
        widget<QLineEdit>(w,"edtBDelay")->setText(QString::number(delay));
        widget<QLineEdit>(w,"edtSaveDir")->setText(root.filePath("data"));
        widget<QLineEdit>(w,"edtTriggersPerFile")->setText("100");
        widget<QLineEdit>(w,"edtFileSuffix")->setText("oracle");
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
                check(!dialog.applyConfig(&error) && error.contains(QStringLiteral("分轮设置已应用")),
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
        w.startListeningWithIPs(two ? QVector<QString>{"127.0.0.2","127.0.0.3"} :
                                     QVector<QString>{"127.0.0.2"}, QStringLiteral("explicit_target_ips"));
        check(w.m_isListening,"raw oracle listen");
        auto& net=*w.m_netController;
        if (applyNow && applyAt!="pre") applyPolicy(timeoutOnly);
        int starts=0;
        widget<QCheckBox>(w,"chkAutoSave")->setChecked(true);
        waitFor([&]{return net.autoSaveEnabled() && net.isSaving();},"automatic paired writer ready");
        const auto autoRequest=net.autoSaveRequestId();
        check(autoRequest>0,"automatic request identity");
        const auto startRaw=[&](int plannedAlines,int plannedControls,bool planTimeoutOnly,int plannedChannels) {
            const int plannedL=plannedAlines/plannedChannels;
            ++starts;
            w.onStartMeasureClicked();
            for(int c=0;c<count;++c) cards[c]->expectCommand(paimage::configCommand(duration,delay,delay));
            if(starts==1 && applyAt=="pending") applyPolicy(!timeoutOnly);
            for(int c=0;c<count;++c) cards[c]->send(8000,std::vector<unsigned char>(60));
            waitFor([&]{return w.m_isMeasuring;},"raw CONFIG then START");
            for(int c=0;c<count;++c) cards[c]->expectCommand(paimage::startCommand());
            const auto s=net.physicalRoundSnapshot();
            check(s.measurementSession && s.roundGeneration==0 && s.configuredLogicalTriggersPerRound==quint64(plannedL) &&
                  s.startupFilterTriggerCount==quint64(plannedControls) && s.disableCountBoundary==planTimeoutOnly,
                  "frozen source plan and fresh identity");
#ifndef PAE_RAW_REPLAY_BASELINE
            check(net.activeAcquisitionSource() && net.activeAcquisitionSource()->rounds.totalAlines==plannedAlines &&
                  net.activeAcquisitionSource()->rounds.channelCount==plannedChannels &&
                  net.activeAcquisitionSource()->source.samplesPerTrig()==samples &&
                  net.activeAcquisitionSource()->source.nCards==count &&
                  net.activeAcquisitionSource()->source.targetIPs.size()==std::size_t(count),
                  "acquisition-owned A/C/L/K, exact targets and sample shape");
            if (!w.m_ringConfigDialog || (!switchImage && applyAt.isEmpty()))
                check(!w.m_ringConfigDialog && !w.m_imagingController->hasActiveService(),
                      "raw START must not build a dialog or start the service");
            else
                check(!w.m_imagingController->hasActiveService(),"raw restart did not reopen imaging");
#endif
            return s.measurementSession;
        };
        struct Column { int tag; bool missing; };
        struct Round {quint64 session, round; QString dir; int fileSequence; std::array<std::vector<Column>,2> column;};
        std::vector<Round> expected;
        const auto enter=[&](quint64 session, int round) {
            waitFor([&]{return !net.lookupAutoSaveRoundDirectory(session,round).isEmpty();},"round bound before raw delivery");
            const QString directory=net.lookupAutoSaveRoundDirectory(session,round);
            check(QFileInfo(directory).absolutePath()==root.absolutePath(),"round owns a direct output directory");
            const auto reused=std::count_if(expected.cbegin(),expected.cend(),[&](const auto& r){return r.dir==directory;});
            if (expected.empty() || expected.front().session==session)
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
                packet[0]=off/payload; packet[2]=number&255; packet[3]=(number>>8)&255;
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
            w.onStartMeasureClicked();
            for(int c=0;c<count;++c) cards[c]->expectCommand(paimage::stopCommand());
            check(!w.m_isMeasuring && net.isSaving() && net.autoSaveRequestId()==autoRequest,
                  "local STOP leaves the writer request alive");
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
        const auto session=startRaw(alines,controls,timeoutOnly,count);
        if (applyAt=="running") applyPolicy(!timeoutOnly);
        int next=65524;
        enter(session,0);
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
        for(int i=0;i<logical;++i) {
            emitTrigger(next++,true,false,two && i==logical-1);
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
                  net.activeAcquisitionSource()->rounds.logicalTriggers==logical &&
                  net.activeAcquisitionSource()->rounds.startupControls==quint64(controls) &&
                  net.activeAcquisitionSource()->rounds.disableCount==timeoutOnly,
                  "ordinary Apply changes only the next raw cadence");
        }
#endif
        if(timeoutOnly)
            waitFor([&]{return net.physicalRoundSnapshot().roundGeneration==2;},"second source idle boundary");
        enter(session,2);
        prefix(next); for(int i=0;i<3;++i) emitTrigger(next++,true);
        QJsonArray stops; stops.append(stopRaw(!rapid && !switchImage));
        const auto newSession=startRaw(switchImage?alines/2:alines,switchImage?3:controls,
                                      switchImage||applyNext?!timeoutOnly:timeoutOnly,
                                      switchImage?2*count:count);
        check(newSession>session,"same listener takes latest accepted cadence on restart");
        enter(newSession,0);
        check(QFileInfo(expected.back().dir).fileName().toInt() ==
                  3 + stops.at(0).toObject().value("timeoutDelta").toString().toInt(),
              "restart binds the existing reservation rather than allocating at START");
        next=100;
        if (switchImage) {for(int i=0;i<3;++i) emitTrigger(next++,false);}
        else prefix(next);
        const int finalScans=(switchImage || applyNext) && !timeoutOnly ? 12 : 3;
        for(int i=0;i<finalScans;++i) emitTrigger(next++,true);
        stops.append(stopRaw(!switchImage));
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
            return receiptCount>=count;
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
        QString writerRequest;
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
                check(!receipt.isEmpty() && receipt.value("admitted").toString().toInt()==int(cols.size()) &&
                      receipt.value("pairedConfirmed").toString().toInt()==int(cols.size()) &&
                      !receipt.value("ioFault").toBool(true) &&
                      receipt.value("sourceIncomplete").toString().toInt()==incomplete,
                      "matching source receipt reports paired writes and input loss separately");
                if(writerRequest.isEmpty()) writerRequest=receipt.value("requestId").toString();
                check(!writerRequest.isEmpty() && receipt.value("requestId").toString()==writerRequest &&
                      !receipt.value("captureId").toString().isEmpty(),"round source capture/writer request");
                for(int lane=0;lane<2;++lane) {
                    const QString fileName=QString("Card%1_Ch%2_oracle_%3.dat").arg(c+1).arg(lane ? "B" : "A")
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
        for(int c=0;c<count;++c) {
            int n=0;
            for(const auto& item:audit) {
                const auto row=item.toObject();
                const auto f=row.value("fields").toObject();
                if(row.value("message").toString()!="save_request_settled" ||
                   f.value("requestId").toString()!=writerRequest || f.value("card").toInt(-1)!=c) continue;
                check(f.value("confirmed").toString().toInt()==totals[c] &&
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
            {"autoRequest",QString::number(autoRequest)},{"writerRequest",writerRequest},
            {"program",QString::fromLatin1(PAIMAGE_GIT_SHA)}});
        QFile::remove(paimageSettingsPath());
        std::cout<<"PASS raw oracle "<<root.path().toStdString()<<": "<<proof.size()<<" exact lane files; "
                 <<totals[0]<<"/"<<totals[1]<<" confirmed pairs, preset "<<logical<<", K="<<controls<<'\n';
    }
