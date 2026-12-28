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

    static void checkHiddenSettings(MainWindow &w) {
        check(w.isVisible(),"check hidden fields on a shown window");
        for (auto name : {"label_5","spnRefreshRate","label_11","edtFileSuffix"}) {
            auto field=widget<QWidget>(w,name);
            check(field->isHidden() && !field->isVisible() && !field->hasFocus() &&
                  field->focusPolicy()==Qt::NoFocus,"INI-only field visible or focusable");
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
        {
            QFile::remove(paimageSettingsPath());
            check(seedPaimageSettings() && !seedPaimageSettings(),
                  "built-in default_settings.ini seeds once when INI is missing");
            MainWindow seeded;
            check(widget<QLineEdit>(seeded,"edtDataTime")->text()=="30000" &&
                  widget<QLineEdit>(seeded,"edtADelay")->text()=="15000" &&
                  widget<QLineEdit>(seeded,"edtBDelay")->text()=="15000" &&
                  widget<QLineEdit>(seeded,"edtPkEnd")->text()=="7500" &&
                  seeded.m_displayInterval==1 &&
                  widget<QLineEdit>(seeded,"edtFileSuffix")->text().isEmpty() &&
                  widget<QComboBox>(seeded,"cmbImagingMode")->currentIndex()==1 &&
                  seeded.m_ringVideoConfig.enabled && seeded.m_ringVideoConfig.resolution==1920 &&
                  seeded.m_ringVideoConfig.fps==60 && seeded.m_directionMode==1,
                  "built-in real-machine INI defaults loaded");
            const auto policy = RoundPolicySettings::loadDefault();
            check(policy.startupFilterTriggerCount==0 && policy.disableCountBoundary,
                  "built-in ring round policy defaults");
            createdPortableSettings=false;
        }
        {
            QSettings seed(temp.filePath("legacy.ini"),QSettings::IniFormat);
            seed.setValue("DisplayParams/RefreshRate",10);
            seed.setValue("SaveParams/FileSuffix","test01");
            seed.sync();
            const auto original=read(seed.fileName());
            QFile::remove(paimageSettingsPath());
            check(seedPaimageSettingsFrom(seed) && !seedPaimageSettingsFrom(seed) &&
                  read(seed.fileName())==original,"one-time read-only migration");
            MainWindow migrated;
            check(migrated.m_displayInterval==10 && widget<QLineEdit>(migrated,"edtFileSuffix")->text()=="test01",
                  "legacy values inherited");
            createdPortableSettings=false;
        }
        struct Case { const char *rate, *suffix; int expected; };
        for (const auto &entry : std::initializer_list<Case>{
             {nullptr,nullptr,1},{"10",nullptr,10},{nullptr,"test01",1},{"10","test01",10},
             {"0","test01",1},{"-1","test01",1},{"abc","test01",1},{"1001","test01",1000}}) {
            clear();
            QSettings prefs(paimageSettingsPath(),QSettings::IniFormat);
            if (entry.rate) prefs.setValue("DisplayParams/RefreshRate",entry.rate);
            if (entry.suffix) prefs.setValue("SaveParams/FileSuffix",entry.suffix);
            prefs.sync();
            for (int pass=0;pass<2;++pass) {
                MainWindow restored;
                check(restored.m_displayInterval==entry.expected &&
                      widget<QSpinBox>(restored,"spnRefreshRate")->value()==entry.expected &&
                      widget<QLineEdit>(restored,"edtFileSuffix")->text()==QString::fromUtf8(entry.suffix),
                      "independent INI defaults, clamp and restart");
                restored.saveSettings();
                prefs.sync();
                check(prefs.value("DisplayParams/RefreshRate").toInt()==entry.expected &&
                      prefs.value("SaveParams/FileSuffix").toString()==QString::fromUtf8(entry.suffix),"INI writeback");
            }
        }
        clear();
        {
            auto seed=paf8::ControlConfig::makeDefault();
            seed.switches.laser=seed.warmup.enabled=true;
            seed.switches.daq=seed.switches.motor=false;
            const auto path=temp.path()+"/cold.json";
            ConfigStore::save(path,seed);
            FpgaControlWorkspace cold(path,std::make_shared<paf8::SimulatedPaf8Firmware>(),true,
                                      paf8::enumerateSerialPorts,paimageSettingsPath());
            check(cold.laser->isChecked() && !cold.daq->isChecked() && !cold.motorOn->isChecked() &&
                  cold.warmup->isChecked() && !cold.warmup->isEnabled() &&
                  widget<QFrame>(cold,"warmupRow")->property("level").toInt()==3,"cold no-target memory");
        }
        for (double seconds : {5.01,86.,100.}) {
            auto seed=paf8::ControlConfig::makeDefault();
            seed.port="COM24";
            seed.motor={2,8642,false};
            seed.channels[4].activeLow=true;
            seed.warmup.enabled=true;
            const auto path=temp.path()+"/legacy-warmup.json";
            ConfigStore::save(path,seed);
            auto root=QJsonDocument::fromJson(read(path)).object();
            root["warmup"]=QJsonObject{{"enabled",true},{"seconds",seconds}};
            const auto original=QJsonDocument(root).toJson();
            write(path,original);
            auto sim=std::make_shared<paf8::SimulatedPaf8Firmware>();
            sim->minorVersion=8;
            const auto ini=temp.filePath("legacy-polarity.ini");
            write(ini,"[FpgaActiveLow]\nLaser1_Q=0\n");
            FpgaControlWorkspace p(path,sim,true,paf8::enumerateSerialPorts,ini);
            p.link->click();
            waitFor([&]{p.refresh();return p.bridge.controller.snapshot().state==S::ConnectedIdle;},"legacy connect");
            p.refresh();
            check(p.port->text()=="COM24" && !p.motor->read().clockwise && p.motor->read().totalSteps==8642 &&
                  p.motor->read().stepsPerCycle==2 && p.seconds->text().toDouble()==seconds &&
                  p.warmup->isChecked() && !p.start->isEnabled() && p.motor->error->text().contains("预热"),
                  "W3 legacy warmup retained and blocked");
            p.start->click();
            p.offline->click();
            widget<QCheckBox>(p,"checkBuzzerAlertOnly")->click();
            const auto frames=sim->frames();
            check(read(path)==original && std::none_of(frames.begin(),frames.end(),[](auto &b){
                return b[1]==0x21 || b[1]==0x22;
            }),"W3 no invalid CONFIG, START or overwrite");
            p.seconds->setText("5.0");
            p.offline->click();
            p.refresh();
            const auto saved=ConfigStore::load(path);
            check(p.start->isEnabled() && saved.warmup.seconds==5 && saved.channels[4].activeLow &&
                  saved.port==seed.port && saved.motor.totalSteps==8642 && !saved.motor.clockwise,
                  "W3 legacy correction preserves unrelated settings");
        }
        std::cout<<"W3 PASS integrated invalid legacy files and buzzer writes"<<std::endl;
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
            auto checkStop=[&](bool active,bool enabled) {
                auto value=p.stop->property("runActive");
                check(value.isValid() && value.toBool()==active && p.stop->isEnabled()==enabled,"STOP state");
            };
            auto buttonColor=[](QPushButton *button) {
                const auto image=button->grab().toImage();
                return image.pixelColor(image.width()/5,image.height()/2);
            };
            checkStop(false,true);
            check(widget<QFrame>(p,"LaserMasterPlate")->property("active").toBool()==p.laser->isChecked() &&
                  widget<QFrame>(p,"warmupRow")->property("level").toInt()==
                      (!p.laser->isChecked()?0:!p.warmup->isChecked()?1:
                       (p.daq->isChecked() || p.motorOn->isChecked())?2:3),"restored plate before first input");
            fw->busy=true;
            p.link->click();
            wait(S::Disconnected);
            fw->busy=false;
            p.link->click(); wait(S::ConnectedIdle);
            checkStop(false,true);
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
            checkStop(true,true);
            fw->delayNext(0x23,150);
            p.stop->click();
            check(state()==S::Stopping,"STOP in flight");
            checkStop(true,false);
            check(buttonColor(p.stop)==QColor("#22262F"),"stopping uses disabled gray");
            wait(S::ConnectedIdle);
            checkStop(false,true);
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
                QFile metadata(path+"/scenes.tsv");
                check(metadata.open(QIODevice::Append | QIODevice::Text),"scene metadata");
                QTextStream out(&metadata);
                out << name << "\t" << w.width() << "x" << w.height() << "\tside="
                    << (p.side->isVisible() ? p.side->width() : 0) << "\tdpi=" << w.logicalDpiX()
                    << " DPR=" << w.devicePixelRatioF() << " renderDPR=2 font=" << w.font().toString()
                    << " DAQ/Motor/Laser/L1/L2/heat/CW=";
                for (auto b : {p.daq,p.motorOn,p.laser,p.laser1,p.laser2,p.warmup,p.motor->direction})
                    out << int(b->isChecked());
                out << " locked=" << !p.motor->steps->isEnabled() << " window_ticks=" << p.chart->windowStart()
                    << "+" << p.chart->windowSpan() << "\n";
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
            auto rect=[&](QWidget *a){return QRect(a->mapTo(&w,QPoint()),a->size());};
            auto acq=widget<QScrollArea>(w,"leftScrollArea");
            auto params=widget<QScrollArea>(w,"paramScroll");
            auto verifyWidth=[&] {
                check(p.width()==acq->width() && p.width()<=264,"paired widths");
                auto viewport=rect(acq->viewport());
                const int expected=widget<QGroupBox>(p,"grpFpgaLog")->width();
                std::cout<<"group widths control="<<expected<<" acquisition="<<widget<QGroupBox>(w,"grpAcquisition")->width()
                         <<" viewport="<<viewport.width()<<" scrollbar="<<acq->verticalScrollBar()->isVisible()<<std::endl;
                checkHiddenSettings(w);
                auto scroll=acq->verticalScrollBar();
                const bool overflow=acq->widget()->height()>acq->viewport()->height();
                check(scroll->isVisible()==overflow && (scroll->maximum()>0)==overflow,"scroll follows content");
                scroll->setValue(scroll->maximum());
                auto diagnostic=widget<QCheckBox>(w,"chkDiagnosticMode");
                check(diagnostic->isEnabled() && diagnostic->visibleRegion().contains(diagnostic->rect().center()),
                      "log controls reachable");
                scroll->setValue(0);
                const auto connect=rect(widget<QGroupBox>(p,"grpFpgaConnect"));
                const auto network=rect(widget<QGroupBox>(w,"grpNetwork"));
                check(qAbs(connect.top()-network.top())<=2 && qAbs(connect.width()-network.width())<=2 &&
                      qAbs(connect.height()-network.height())<=2,"paired top cards");
                for(auto name:{"grpNetwork","grpAcquisition","grpDisplay","grpImaging","grpSave","grpLog"}) {
                    auto frame=rect(widget<QGroupBox>(w,name));
                    check(frame.width()==expected && frame.left()>=viewport.left() && frame.right()<=viewport.right(),
                          "visible group width differs from control");
                }
                for(auto name:{"label_6","edtPkStart","edtPkEnd","edtSaveDir","btnSelectDir",
                               "chkAutoSave","btnToggleSave","chkRealtimeImaging","btnImagingConfig",
                               "btnExportDiagnostic","chkDiagnosticMode"}) {
                    const auto r=rect(widget<QWidget>(w,name));
                    const auto viewport=rect(acq->viewport());
                    if(r.left()<viewport.left() || r.right()>viewport.right()) throw std::runtime_error(name);
                }
                for(auto b:{p.daq,p.motorOn,p.laser,p.laser1,p.laser2,p.warmup,p.motor->direction}) {
                    const auto viewport=rect(params->viewport());
                    check(rect(b).left()>=viewport.left() && rect(b).right()<=viewport.right(),"switch width");
                }
                const auto a=rect(p.autoReturn_), b=rect(p.returnMotor_), row=rect(widget<QWidget>(p,"returnRow"));
                check(a.height()==30 && b.height()==30 && row.height()==30 && a.top()==b.top() &&
                      a.right()+7==b.left() && row.contains(a) && row.contains(b) &&
                      rect(p.motor->direction).bottom()<row.top() && rect(params->viewport()).contains(row) &&
                      w.childAt(a.center())==p.autoReturn_ && w.childAt(b.center())==p.returnMotor_ &&
                      p.autoReturn_->accessibleName()=="自动复位" && p.autoReturn_->objectName()=="checkAutoReturn",
                      "A5 return controls placement, clipping and hit test");
                check(widget<QLabel>(w,"label_6")->text()=="统计范围:","compact display labels");
                check(p.stop->height()>=34 && p.start->height()>=34 && p.offline->height()>=34 &&
                      rect(p.link).left()>rect(p.portCombo).right() && p.link->height()==30 &&
                      p.portCombo->height()==30 && rect(p.link).top()==rect(p.portCombo).top() &&
                      rect(p.start).top()==rect(p.offline).top() && rect(p.stop).top()>rect(p.start).bottom() &&
                      qAbs(rect(p.stop).left()-rect(p.start).left())<=1 &&
                      qAbs(rect(p.stop).right()-rect(p.offline).right())<=1,"connection/run geometry");
            };
            auto *buzzer=widget<QCheckBox>(p,"checkBuzzerAlertOnly");
            auto *direction=p.motor->direction;
            auto plan=[&]() -> const paf8::Compiled& {return ChartTestAccess::plan(*p.chart);};
            auto polarity=[&](int bits){
                check(plan().config.at(2)==bits,"compiled polarity");
                for(int g:ChannelTable::kIntegratedRowChannels)
                    check(plan().pulses[g].activeLow==bool(bits & (1<<g)),"preview polarity");
            };
            auto setBits=[&](int bit){
                QSettings prefs(paimageSettingsPath(),QSettings::IniFormat);
                prefs.setValue("FpgaActiveLow/DAQ",bit);
                prefs.setValue("FpgaActiveLow/Laser1_Q",bit);
                prefs.sync();
            };
            p.laser2->setChecked(true);
            p.warmup->setChecked(true);
            p.motor->total->setText("4400");
            const int channels[]={7,0,3,4,5,6};
            const int delays[]={160,10,0,160,25000,160};
            auto field=[&](int r,int j){return p.table->fields[r][j];};
            for(int r=0;r<6;++r) {
                field(r,0)->setText(r<2?"40":"20");
                field(r,1)->setText("10");
                field(r,2)->setText(QString::number(delays[r]));
            }
            check(!p.side->isVisible(),"collapsed default");
            capture("01-collapsed");
            mouse(w.m_sideToggle);
            checkLayout();
            capture("02-channels");
            check(buttonColor(p.stop).lightness()<65 && buttonColor(p.stop)!=QColor("#22262F"),"idle stop enabled gray");
            for (auto name:{"btnConnect","btnStartListen","btnStartMeasure","btnToggleSave"}) {
                auto button=widget<QPushButton>(w,name);
                const bool enabled=button->isEnabled();
                const auto previous=button->property("state");
                if (button!=p.link)
                    button->setProperty("state",button==widget<QPushButton>(w,"btnStartListen")?"stopping":
                                        button==widget<QPushButton>(w,"btnStartMeasure")?"measuring":"saving");
                button->setEnabled(false);
                button->style()->unpolish(button);
                button->style()->polish(button);
                check(buttonColor(button)==QColor("#22262F"),"disabled state overrides active button color");
                button->setProperty("state",previous);
                button->setEnabled(enabled);
                button->style()->unpolish(button);
                button->style()->polish(button);
            }
            auto sample=[](QWidget *control,int x,const char *key) {
                const auto img=control->parentWidget()->grab(control->geometry()).toImage();
                const auto color=img.pixelColor(qRound(x*img.devicePixelRatio()),img.height()/2);
                std::cout<<"R2 pixel "<<key<<" "<<color.name().toStdString()<<std::endl;
                return color;
            };
            auto listen=widget<QPushButton>(w,"btnStartListen");
            const auto oldState=listen->property("state");
            const bool wasEnabled=listen->isEnabled();
            auto listenColor=[&](QVariant state,bool enabled,const char *key) {
                listen->setProperty("state",state);
                listen->setEnabled(enabled);
                listen->style()->unpolish(listen);
                listen->style()->polish(listen);
                return sample(listen,12,key);
            };
            auto colorNear=[](QColor actual,QColor target) {
                return qAbs(actual.red()-target.red())<=3 && qAbs(actual.green()-target.green())<=3 &&
                       qAbs(actual.blue()-target.blue())<=3;
            };
            check(colorNear(listenColor({},true,"listen"),QColor("#347DEE")) &&
                  colorNear(listenColor("stopping",true,"stopping"),QColor("#C84247")) &&
                  colorNear(listenColor({},true,"restored"),QColor("#347DEE")) &&
                  listenColor("stopping",false,"disabled")==QColor("#22262F"),"listener palette");
            listenColor(oldState,wasEnabled,"original");
            check(p.link->property("connState")=="connected" && p.link->isEnabled() &&
                  colorNear(sample(p.link,8,"connected"),QColor("#239066")),"connected green");
            auto plate=widget<QFrame>(p,"LaserMasterPlate");
            auto heat=widget<QFrame>(p,"warmupRow");
            auto unit=widget<QLabel>(p,"warmupUnit");
            auto checkHeat=[&](int level) {
                const char *colors[]={"#1B1F27","#2A313B","#D6E0DD","#5B6866"};
                check(heat->property("level").isValid() && heat->property("level").toInt()==level &&
                      sample(heat,p.seconds->mapTo(heat,QPoint()).x()-3,colors[level])==QColor(colors[level]),
                      "warmup logical state and fill");
            };
            checkHeat(2);
            check(qAbs(rect(plate).left()-rect(p.daq).left())<=2 &&
                  qAbs(rect(plate).right()-rect(p.motorOn).right())<=2 && plate->property("active").toBool() &&
                  heat->property("level").toInt()==2,"initial master geometry and state");
            // Hit-test from the shown window so disabled children and gaps route normally.
            auto pointClick=[&](QPoint pos,QPoint end=QPoint()) {
                auto target=w.childAt(pos);
                check(target && target->visibleRegion().contains(target->mapFrom(&w,pos)),"coordinate target visible");
                for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
                    const bool down=type==QEvent::MouseButtonPress;
                    const QPoint pt=down || end.isNull()?pos:end;
                    QMouseEvent e(type,target->mapFrom(&w,pt),w.mapToGlobal(pt),Qt::LeftButton,
                                  down?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
                    QApplication::sendEvent(target,&e);
                }
            };
            auto hit=[&](QAbstractButton *button,QPoint pos,int expected) {
                int count=0;
                auto connection=QObject::connect(button,&QAbstractButton::toggled,[&]{++count;});
                pointClick(pos);
                QObject::disconnect(connection);
                check(count==expected,"coordinate toggle count");
            };
            auto track=[&](QWidget *b){return QPoint(rect(b).right()-16,rect(b).center().y());};
            for (auto b:{p.daq,p.motorOn,p.laser,p.laser1,p.laser2}) {
                hit(b,rect(b).center(),1);
                hit(b,track(b),1);
            }
            auto displaySwitch=widget<QCheckBox>(w,"chkEnableDisplay");
            hit(displaySwitch,rect(displaySwitch).topLeft()+QPoint(12,12),1);
            hit(displaySwitch,track(displaySwitch),1);
            displaySwitch->setFocus();
            for (int n=0;n<2;++n)
                for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                    QKeyEvent e(type,Qt::Key_Space,Qt::NoModifier);
                    QApplication::sendEvent(displaySwitch,&e);
                    if(type==QEvent::KeyRelease) check(displaySwitch->isChecked()==bool(n),"capsule Space");
                }
            hit(p.laser,QPoint(rect(p.laser1).right()+2,rect(p.laser1).center().y()),0);
            auto gap=QPoint(rect(p.seconds).left()-2,rect(heat).center().y());
            hit(p.warmup,rect(p.warmup).center(),1);
            hit(p.warmup,rect(p.seconds).center(),0);
            hit(p.warmup,rect(p.seconds).topLeft(),0);
            hit(p.warmup,rect(unit).center(),1);
            hit(p.warmup,rect(p.seconds).center(),0);
            hit(p.warmup,rect(p.seconds).topLeft(),0);
            pointClick(rect(p.seconds).center(),gap);
            pointClick(gap,rect(p.seconds).center());
            check(p.warmup->isChecked(),"editor drag exclusion");
            hit(p.warmup,gap,1);
            hit(p.warmup,rect(p.warmup).topLeft()+QPoint(16,15),1);
            check(p.seconds->width()>=48 && p.seconds->fontMetrics().horizontalAdvance("85")+10<=p.seconds->width() &&
                  p.seconds->fontMetrics().horizontalAdvance("5.01")+10<=p.seconds->width(),"seconds fit");
            hit(p.laser2,track(p.laser2),1);
            p.laser2->clearFocus();
            displaySwitch->clearFocus();
            capture("02-laser1-on-laser2-off");
            hit(p.laser2,track(p.laser2),1);
            verifyWidth();
            check(w.size()==QSize(1920,1080) && p.side->width()==520,"wide allocation");
            auto left=widget<QGroupBox>(w,"grpFpgaLog"),right=widget<QGroupBox>(w,"grpLog");
            auto txt=widget<QTextEdit>(w,"txtLog");
            std::cout<<"log edges "<<rect(p.log).top()<<" "<<rect(txt).top()<<" groups "
                     <<rect(left).bottom()<<" "<<rect(right).bottom()<<std::endl;
            check(left->title()=="控制日志" && right->title()=="采集日志" && p.log->height()==112 &&
                  rect(buzzer).top()>rect(p.log).bottom() && !p.motor->summary->isVisible() &&
                  qAbs(rect(p.log).top()-rect(txt).top())<=2 && qAbs(rect(p.log).bottom()-rect(txt).bottom())<=2 &&
                  qAbs(rect(left).bottom()-rect(right).bottom())<=2,"paired logs");
            auto controlBar=params->verticalScrollBar(), acqBar=acq->verticalScrollBar();
            auto outputs=p.daq->parentWidget();
            auto connection=widget<QGroupBox>(p,"grpFpgaConnect");
            auto run=p.stop->parentWidget();
            const int controlHeight=left->height(), acqHeight=right->height();
            auto verifyLogs=[&] {
                // A slow offscreen paint can consume a whole pump interval before queued resize events.
                QApplication::processEvents();
                std::cout<<"R2 layout "<<w.width()<<"x"<<w.height()<<" max="<<controlBar->maximum()
                         <<","<<acqBar->maximum();
                for(QWidget *card:QList<QWidget*>{left,right,p.log,txt,outputs,p.motor}) {
                    const auto box=rect(card);
                    std::cout<<" "<<box.x()<<","<<box.y()<<","<<box.width()<<","<<box.height();
                }
                std::cout<<std::endl;
                check(left->height()==controlHeight && right->height()==acqHeight &&
                      p.log->height()==112 && txt->height()==112,"fixed log dimensions");
                for(auto area:{params,acq}) {
                    const auto viewport=rect(area->viewport());
                    const auto bar=area->verticalScrollBar();
                    const auto margins=area->widget()->layout()->contentsMargins();
                    const int pad=bar->maximum()?1:6;
                    check(bar->isVisible()==(bar->maximum()>0) && margins.left()==pad && margins.right()==pad &&
                          area->horizontalScrollBar()->maximum()==0,"responsive margins");
                    for(auto card:area->widget()->findChildren<QGroupBox*>(QString(),Qt::FindDirectChildrenOnly)) {
                        auto box=rect(card);
                        check(box.width()==244 && box.left()>=viewport.left() && box.right()<=viewport.right(),
                              "244 px card inside viewport");
                    }
                }
                check(connection->width()==244 && run->width()==244 && rect(&p).contains(rect(run)) &&
                      rect(&p).contains(rect(connection)) && rect(run).contains(rect(p.stop)),"fixed cards fit");
                if(!controlBar->maximum() && !acqBar->maximum()) {
                    check(qAbs(rect(left).top()-rect(right).top())<=2 && qAbs(rect(left).bottom()-rect(right).bottom())<=2 &&
                          qAbs(rect(p.log).top()-rect(txt).top())<=2 && qAbs(rect(p.log).bottom()-rect(txt).bottom())<=2 &&
                          rect(params->viewport()).bottom()-rect(left).bottom()==6 &&
                          rect(acq->viewport()).bottom()-rect(right).bottom()==6,"aligned logs at bottom");
                }
            };
            verifyLogs();
            auto resizeHeight=[&](int h) {
                w.resize(1920,h);
                pump(35);
                check(w.height()==h,"logical resize");
            };
            auto threshold=[&](QScrollBar *bar) {
                int low=768,high=1080;
                while(high-low>1) {
                    const int mid=(low+high)/2;
                    resizeHeight(mid);
                    if(bar->maximum()) low=mid;
                    else high=mid;
                }
                return low;
            };
            const int controlLimit=threshold(controlBar), acqLimit=threshold(acqBar);
            std::cout<<"R2 first overflow control="<<controlLimit<<" acquisition="<<acqLimit<<std::endl;
            check(controlLimit<acqLimit,"independent overflow interval");
            const int medium=(1080+acqLimit)/2;
            for(int h:{medium,acqLimit+1,acqLimit,acqLimit-1,controlLimit+1,controlLimit,controlLimit-1}) {
                resizeHeight(h);
                verifyLogs();
                check((controlBar->maximum()>0)==(h<=controlLimit) &&
                      (acqBar->maximum()>0)==(h<=acqLimit),"independent scrollbar threshold");
                if(h==medium) capture("18-medium");
                if(h==acqLimit) capture("19-single-scroll");
            }
            resizeHeight(1080);
            verifyLogs();
            check(!controlBar->maximum() && !acqBar->maximum(),"large restored");
            int changes=0;
            auto listener=QObject::connect(direction,&QAbstractButton::toggled,[&]{++changes;});
            auto gesture=[&](int from,int to,bool expected,bool enabled=true) {
                changes=0;
                for(auto type:{QEvent::MouseButtonPress,QEvent::MouseMove,QEvent::MouseButtonRelease}) {
                    QPoint pos(direction->width()*(type==QEvent::MouseButtonPress?from:to)/4,direction->height()/2);
                    QMouseEvent e(type,pos,direction->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                                  type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
                    QApplication::sendEvent(direction,&e);
                }
                check(changes==int(enabled) && p.motor->read().clockwise==expected &&
                      plan().clockwise==(enabled && expected),"direction gesture");
            };
            gesture(1,1,false);
            check(sample(direction,12,"ccw")==QColor("#BDC6D4"),"CCW fill");
            gesture(3,3,true);
            check(sample(direction,direction->width()-12,"cw")==QColor("#BDC6D4"),"CW fill");
            gesture(3,3,false);
            gesture(1,3,true);
            gesture(3,1,false);
            changes=0;
            for(auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                QKeyEvent key(type,Qt::Key_Space,Qt::NoModifier);
                QApplication::sendEvent(direction,&key);
            }
            check(changes==1 && p.motor->read().clockwise && plan().clockwise,"space direction");
            p.motorOn->click();
            gesture(1,1,true,false);
            const auto muted=sample(direction,direction->width()-12,"cw-disabled");
            const auto trackColor=sample(direction,12,"track-disabled");
            auto blend=[](int base,int ink){return qRound(.52*base+.48*ink);};
            const QColor composite(blend(trackColor.red(),189),blend(trackColor.green(),198),blend(trackColor.blue(),212));
            check(direction->isChecked() && !direction->isEnabled() && colorNear(muted,composite) &&
                  muted.lightness()>trackColor.lightness()+60,"disabled direction contrast");
            checkHeat(2);
            QObject::disconnect(listener);
            p.daq->click();
            p.warmup->click();
            check(!p.warmup->isEnabled() && !p.seconds->isEnabled() && p.laser1->isEnabled() &&
                  p.laser2->isEnabled(),"waitsForLaser gate");
            hit(p.warmup,gap,0);
            hit(p.warmup,rect(unit).center(),0);
            checkHeat(3);
            capture("06-disabled");
            for(auto target:{p.daq,p.motorOn}) {
                target->click();
                checkHeat(2);
                check(p.warmup->isChecked() && p.seconds->isEnabled(),"single target restores memory");
                target->click();
                checkHeat(3);
            }
            p.motorOn->click();
            p.daq->click();
            p.warmup->setChecked(true);
            p.laser->click();
            check(!p.laser1->isEnabled() && !p.laser2->isEnabled() && p.laser1->isChecked() &&
                  p.laser2->isChecked() && !p.seconds->isEnabled(),"master gating");
            hit(p.warmup,gap,0);
            hit(p.warmup,rect(unit).center(),0);
            hit(p.laser1,track(p.laser1),0);
            check(!plate->property("active").toBool() && heat->property("level").toInt()==0,"master off");
            checkHeat(0);
            capture("07-master-off");
            p.laser->click();
            check(p.seconds->isEnabled() && p.laser1->isChecked() && p.laser2->isChecked(),"restore children");
            p.laser2->click();
            field(0,1)->setFocus();
            check(field(0,1)->hasFocus(),"cell focus");
            capture("08-cell-focus");
            p.laser2->click();
            check(p.table->columnCount()==4,"compact table");
            const QStringList names={"DAQ","Motor1","Laser1 CLK","Laser1 Q","Laser2 CLK","Laser2 Q"};
            for(int r=0;r<6;++r) {
                int g=channels[r];
                auto control=g==7?p.daq:g==0?p.motorOn:g<5?p.laser1:p.laser2;
                for(bool enabled:{false,true}) {
                    control->setChecked(enabled);
                    const auto desc=names[r]+QString(" J3-%1 ").arg(paf8::pins[g])+(enabled?"已启用":"已关闭");
                    check(p.table->item(r,0)->text().isEmpty() && p.table->item(r,0)->data(Qt::AccessibleTextRole)==desc &&
                          p.table->cellWidget(r,0)->accessibleName()==desc,"channel identity");
                    auto lines=p.table->cellWidget(r,0)->layout();
                    check(lines->count()==3 && lines->itemAt(0)->widget()->styleSheet().contains(enabled?"#6CAEFF":"#8E97A8") &&
                          lines->itemAt(2)->widget()->styleSheet().contains(enabled?"#52D67B":"#8E97A8"),
                          "channel mirror retains theme");
                    for(int j=0;j<3;++j)
                        check(field(r,j)->isEnabled()==enabled && p.table->cellWidget(r,j+1)==field(r,j) &&
                              field(r,j)->objectName()==QString("ch%1_%2").arg(g).arg(j),"editor mapping");
                }
            }
            auto dark=[](QWidget *pane,const QSet<QRgb> &traces=QSet<QRgb>{}){
                // Dense pulses fill bands in overview. Check the dark surface
                // separately from the exact foreground colors verified below.
                auto image=pane->grab().toImage();
                int n=0,dim=0;
                for(int y=0;y<image.height();y+=8) for(int x=0;x<image.width();x+=8) {
                    const auto pixel=image.pixelColor(x,y);
                    if (traces.contains(pixel.rgb())) continue;
                    ++n;
                    if(pixel.lightness()<120) ++dim;
                }
                check(n*128>=image.width()*image.height() && dim*4>n*3,"dark background pixels");
            };
            dark(p.table);
            p.tabs->setCurrentIndex(1);
            capture("03-timing");
            const QStringList chartNames={"DAQ","Motor1 STEP","Motor1 DIR","Laser1 CLK","Laser1 Q","Laser2 CLK","Laser2 Q"};
            const int order[]={7,0,-1,3,4,5,6};
            const char *colors[]={"#E5A257","#5A9CF8","#5A9CF8","#35BBA0","#35BBA0","#4CC57A","#4CC57A"};
            QSet<QRgb> traces;
            for(auto color:colors) traces.insert(QColor(color).rgb());
            dark(p.chart,traces);
            auto checkChart=[&] {
                const auto pr=p.chart->plotRect();
                const int rowH=pr.height()/7;
                std::cout<<"R2 chart "<<p.chart->width()<<"x"<<p.chart->height()<<" plot="
                         <<pr.x()<<","<<pr.y()<<","<<pr.width()<<","<<pr.height()<<" row="<<rowH<<std::endl;
                check(!pr.isEmpty() && pr.left()==98 && pr.width()==p.chart->width()-114,"integrated plot");
                QFont name("Microsoft YaHei UI"),pin("Consolas"),stateFont=name;
                name.setPixelSize(rowH<52?11:12);
                name.setBold(true);
                stateFont.setPixelSize(rowH<52?10:11);
                pin.setPixelSize(stateFont.pixelSize());
                const int lineH=rowH<52?rowH/3:QFontMetrics(name).height();
                auto fits=[&](QFont font,QString label) {
                    QFontMetrics fm(font);
                    return fm.horizontalAdvance(label)<=86 && fm.height()<=lineH;
                };
                check(3*lineH<=rowH && fits(name,"Motor1 STEP") && fits(pin,"J3-21") &&
                      fits(stateFont,"低 · 顺时针") && fits(stateFont,"高 · 逆时针"),"three-line metrics");
                auto hint=p.chart->findChild<QLabel*>();
                check(hint && hint->y()>pr.bottom()+28 && hint->height()>=hint->heightForWidth(hint->width()),
                      "timing hint clears axis");
            };
            checkChart();
            auto zoom=[](TimingChart *chart,QPoint pt,int steps) {
                QWheelEvent event(pt,chart->mapToGlobal(pt),QPoint(),QPoint(0,120*steps),
                                  Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
                QApplication::sendEvent(chart,&event);
            };
            const auto origin=p.chart->plotRect().topLeft()+QPoint(1,12);
            auto chartMouse=[&](QEvent::Type type,QPoint pt,Qt::MouseButtons buttons) {
                QMouseEvent e(type,pt,p.chart->mapToGlobal(pt),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                              buttons,Qt::NoModifier);
                QApplication::sendEvent(p.chart,&e);
            };
            chartMouse(QEvent::MouseMove,origin,Qt::NoButton);
            check(!p.chart->hoverText().isEmpty(),"hover near new axis");
            capture("21-hover");
            zoom(p.chart,origin,3);
            check(p.chart->windowSpan()<plan().sequenceEnd,"wheel near new axis");
            const auto beforePan=p.chart->windowStart();
            chartMouse(QEvent::MouseButtonPress,origin+QPoint(30,0),Qt::LeftButton);
            chartMouse(QEvent::MouseMove,origin,Qt::LeftButton);
            chartMouse(QEvent::MouseButtonRelease,origin,Qt::NoButton);
            check(p.chart->windowStart()>beforePan,"drag near new axis");
            chartMouse(QEvent::MouseButtonDblClick,origin,Qt::LeftButton);
            TimingChart probe(nullptr,TimingChart::Mode::Integrated);
            probe.setDarkTheme(true);
            probe.setPlan(plan());
            probe.setAttribute(Qt::WA_ShowWithoutActivating);
            probe.show();
            for(int width:{244,245,246,464,465,466,839,840,841}) {
                probe.resize(width+114,460);
                pump(20);
                probe.jumpOverview();
                const auto plot=probe.plotRect();
                check(!plot.isEmpty() && plot.width()==width,"division probe width");
                auto axisImage=[&] {
                    const auto img=probe.grab().toImage();
                    const auto dpr=img.devicePixelRatio();
                    return img.copy(0,qCeil((plot.bottom()+2)*dpr),qRound((width+98)*dpr),qFloor(26*dpr));
                };
                const auto before=axisImage();
                zoom(&probe,plot.center(),55);
                check(probe.windowStart()/probe.windowSpan()>1000,"far relative zoom");
                const auto after=axisImage();
                const int boundary=qFloor(98*after.devicePixelRatio());
                const QRect unitBox(0,0,boundary,after.height());
                check(before.copy(unitBox)==after.copy(unitBox),"relative ticks clear time unit");
                const auto axis=after.copy(boundary,0,after.width()-boundary,after.height());
                const int divisions=width>=840?8:width>=465?4:width>=245?2:1;
                for(int i=0;i<=divisions;++i) {
                    const int x=i*axis.width()/divisions;
                    int ink=0;
                    for(int j=qMax(0,x-18);j<qMin(axis.width(),x+18);++j)
                        for(int y=0;y<axis.height();++y)
                            ink+=axis.pixelColor(j,y).lightness()>90;
                    check(ink>5,"tick label visible");
                }
            }
            for(int row=0;row<7;++row)
                check(p.chart->channelForRow(row)==order[row] && p.chart->rowName(row)==chartNames[row] &&
                      p.chart->channelColor(order[row])==QColor(colors[row]),"timing order/color");
            probe.hide();
            check(p.chart->windowStart()==0 && p.chart->windowSpan()==plan().sequenceEnd &&
                  plan().sequenceEnd==115ull*paf8::kClockHz,"true overview");
            ChartTestAccess::scanWindow(*p.chart);
            capture("09-scan-50ms");
            for(int g:channels) {
                auto edges=p.chart->visibleEdges(g);
                check(!edges.empty() && edges[0]==plan().warmupBoundaryTicks+
                      uint64_t(g==7?160:g==0?10:g==3?0:g==4?160:g==5?25000:25160)*50,"scan edges");
                if(g==0 || g==7) check(edges.size()>=2 && edges[1]-edges[0]==1250000,"scan period");
            }
            setBits(1);
            p.offline->click();
            polarity(0x90);
            ChartTestAccess::scanWindow(*p.chart);
            capture("10-inverted-50ms");
            // Keep both Q trains alternating while changing each channel's other fields.
            const int rates[]={31,32,16,16,16,16};
            for(int r=0;r<6;++r) {
                field(r,0)->setText(QString::number(rates[r]));
                field(r,1)->setText(QString::number(11+r));
                field(r,2)->setText(QString::number(21+r));
            }
            polarity(0x90);
            direction->click();
            polarity(0x90);
            direction->click();
            p.offline->click();
            auto loaded=ConfigStore::load(config);
            for(int r=0;r<6;++r) {
                const int g=channels[r];
                const auto &c=loaded.channels[g];
                const auto &pulse=plan().pulses[g];
                check(c.frequencyHz==rates[r] && c.widthUs==11+r && c.delayUs==21+r &&
                      pulse.width==uint64_t(11+r)*50 && pulse.period==std::llround(5e7/rates[r]) &&
                      pulse.delay==(g==7||g==0||g==4||g==6?plan().warmupBoundaryTicks:0)+
                                   uint64_t(21+r+((g==4||g==6)?20+r:0))*50,"six saved pulse values");
                check(field(r,0)->toolTip().contains("周期") && field(r,1)->toolTip().contains("ticks"),"value tips");
            }
            check(field(3,2)->toolTip().contains("23 + 24 = 47") &&
                  field(5,2)->toolTip().contains("25 + 26 = 51"),"laser Q offsets");
            field(0,0)->setText("bad");
            buzzer->click();
            auto persisted=ConfigStore::load(config);
            check(persisted.channels[7].frequencyHz==31 && persisted.channels[7].activeLow &&
                  persisted.channels[4].activeLow && persisted.buzzerAlertOnly==buzzer->isChecked(),"buzzer isolated");
            field(0,0)->setText("31");
            polarity(0x90);
            {
                FpgaControlWorkspace restarted(config,std::make_shared<paf8::SimulatedPaf8Firmware>(),true,
                                               paf8::enumerateSerialPorts,paimageSettingsPath());
                check(ChartTestAccess::plan(*restarted.chart).config.at(2)==0x90,"restart polarity");
                for(int r=0;r<6;++r)
                    for(int j=0;j<3;++j)
                        check(restarted.table->fields[r][j]->text()==field(r,j)->text(),"six channels restart");
            }
            p.warmup->setChecked(true);
            p.start->click(); wait(S::Running);
            check(!p.daq->parentWidget()->isEnabled() && p.warmup->isChecked() && buzzer->isEnabled() &&
                  params->isEnabled(),"running output lock with live buzzer");
            checkHeat(2);
            check(p.motor->isEnabled() && !p.motor->steps->isEnabled() && !p.motor->total->isEnabled() &&
                  !p.motor->direction->isEnabled() && p.autoReturn_->isEnabled() && !p.autoReturn_->isChecked(),
                  "A5 running lock leaves auto return live");
            const auto originalConfig=read(config);
            hit(p.autoReturn_,track(p.autoReturn_),1);
            check(p.autoReturn_->isChecked() && !p.motor->direction->isEnabled(),"A5 running toggle");
            capture("17-running-warmup");
            hit(p.autoReturn_,track(p.autoReturn_),1);
            check(!p.autoReturn_->isChecked() && read(config)==originalConfig,"A5 transient toggle");
            std::cout<<"A5 PASS return row, running toggle and direction locks DPR="<<w.devicePixelRatioF()<<std::endl;
            p.stop->click(); wait(S::ConnectedIdle);
            p.warmup->setChecked(false);
            p.chart->jumpOverview();
            p.tabs->setCurrentIndex(2);
            MainWindow::testSample={{10,0}};
            fw->delayNext(0x24,10);
            p.start->click(); wait(S::Running);
            setBits(0);
            check(!p.offline->isEnabled() && !p.daq->isEnabled(),"locked controls");
            p.offline->click();
            buzzer->click();
            polarity(0x90);
            check(ConfigStore::load(config).channels[7].activeLow,"locked INI isolation");
            const auto frames=fw->frames();
            auto last=std::find_if(frames.rbegin(),frames.rend(),[](const auto &b){return b.at(1)==0x21;});
            check(last!=frames.rend() && last->at(5)==0x90,"wire polarity bits");
            fw->advance(50000000);
            MainWindow::testSample={{10,fw->status().counts[7]}};
            waitFor([&]{return w.m_fpgaRun.observation.paired;},"paired STATUS");
            auto *statusTable=widget<QTableWidget>(*p.status,"statusTable");
            check(statusTable->columnCount()==3 && statusTable->horizontalHeaderItem(1)->text()=="实测计数" &&
                  statusTable->horizontalHeaderItem(2)->text()=="计划计数","merged status columns");
            auto verifyCounts=[&](const paf8::ControllerSnapshot &snapshot) {
                check(snapshot.report && snapshot.hasPlanSummary && snapshot.plannedFinite,"finite report");
                p.status->refresh(snapshot);
                for(int r=0;r<6;++r) {
                    const int g=channels[r];
                    auto cell=statusTable->cellWidget(r,0);
                    const auto desc=names[r]+QString(" J3-%1").arg(paf8::pins[g]);
                    check(cell && cell->accessibleName()==desc && statusTable->item(r,0)->text().isEmpty() &&
                          statusTable->item(r,0)->data(Qt::AccessibleTextRole)==desc,"status channel and pin");
                    check(statusTable->item(r,1)->text()==QString::number(snapshot.report->counts[g]) &&
                          statusTable->item(r,2)->text()==QString::number(snapshot.plannedCounts[g]),"status counts by hardware channel");
                }
            };
            auto distinct=p.bridge.controller.snapshot();
            check(distinct.report.has_value(),"live status available");
            for(int g:channels) {
                distinct.report->counts[g]=101+g;
                distinct.plannedCounts[g]=10001+g;
            }
            verifyCounts(distinct);
            verifyCounts(p.bridge.controller.snapshot());
            checkStop(true,true);
            check(buttonColor(p.stop).red()>180 && buttonColor(p.stop).green()<90,"running stop coral");
            hit(p.warmup,gap,0);
            hit(p.laser,track(p.laser),0);
            check(plate->property("active").toBool() && !p.laser->isEnabled(),"running lock retains plate");
            checkHeat(1);
            capture("04-status");
            dark(p.status);
            p.stop->click(); wait(S::ConnectedIdle);
            MainWindow::testSample.reset();
            w.resize(1280,768);
            w.m_nCards=1;
            w.rebuildDynamicUI();
            checkLayout();
            check(w.size()==QSize(1280,768) && w.m_sideWidth==520,"narrow preserves preference");
            verifyWidth();
            verifyLogs();
            check(controlBar->maximum()>0 && acqBar->maximum()>0 && !controlBar->value() &&
                  rect(params->viewport()).contains(rect(outputs)) && rect(params->viewport()).contains(rect(p.motor)),
                  "both parameter cards fully visible");
            const auto fixedConnect=rect(connection), fixedRun=rect(run), fixedStop=rect(p.stop);
            const bool initialBuzzer=buzzer->isChecked();
            controlBar->setValue(controlBar->maximum());
            capture("16-control-scroll");
            check(!acqBar->value() && rect(connection)==fixedConnect && rect(run)==fixedRun &&
                  rect(p.stop)==fixedStop && rect(params->viewport()).contains(rect(left)) &&
                  w.childAt(rect(buzzer).center())==buzzer,"fixed STOP and reachable buzzer");
            hit(buzzer,rect(buzzer).center(),1);
            hit(buzzer,rect(buzzer).center(),1);
            check(buzzer->isChecked()==initialBuzzer,"buzzer restored");
            controlBar->setValue(0);
            acqBar->setValue(acqBar->maximum());
            pump(30);
            check(!controlBar->value() && rect(acq->viewport()).contains(rect(right)),"independent acquisition scroll");
            for(auto name:{"chkDiagnosticMode","btnExportDiagnostic"}) {
                auto action=widget<QWidget>(w,name);
                check(action->isEnabled() && w.childAt(rect(action).center())==action,"acquisition footer hit");
            }
            acqBar->setValue(0);
            w.resize(1920,1080);
            pump(80);
            verifyLogs();
            check(!controlBar->maximum() && !acqBar->maximum(),"reverse resize");
            capture("20-restored");
            w.resize(1280,768);
            checkLayout();
            auto tabsAtWidth=[&](QString prefix) {
                for(int tab=0;tab<3;++tab) {
                    p.tabs->setCurrentIndex(tab);
                    capture(prefix+QString::number(tab));
                    checkLayout();
                    if(tab==0) {
                        check(p.table->horizontalScrollBar()->maximum()==0,"no horizontal scroll");
                        for(int i=0;i<4;++i)
                            check(p.table->columnWidth(i)>=p.table->horizontalHeader()->fontMetrics()
                                  .horizontalAdvance(p.table->horizontalHeaderItem(i)->text())+2,"header fit");
                        for(int r=0;r<6;++r) {
                            auto cell=p.table->cellWidget(r,0);
                            check(cell->height()>=cell->sizeHint().height() && cell->width()>=cell->sizeHint().width(),"channel fit");
                        }
                    } else if(tab==1) {
                        checkChart();
                        check(p.tabs->rect().contains(QRect(p.chart->mapTo(p.tabs,QPoint()),p.chart->size())),"chart fit");
                    }
                }
            };
            tabsAtWidth("11-auto-1280-");
            w.m_rightSplitter->setSizes({w.m_rightSplitter->width()-w.m_rightSplitter->handleWidth()-360,360});
            p.warmup->setChecked(true);
            tabsAtWidth("12-minimum-");
            check(plan().warmupBoundaryTicks>0 && p.side->width()==360,"narrow warmup");
            p.warmup->setChecked(false);
            const int normalRange=controlBar->maximum();
            for(bool bottom:{false,true}) {
                controlBar->setValue(bottom?normalRange:0);
                p.motor->steps->setText("0");
                p.offline->click();
                capture(bottom?"13-invalid-bottom":"13-invalid");
                check(p.motor->error->isVisible() && rect(params->viewport()).contains(rect(p.motor->error)) &&
                      controlBar->maximum()>normalRange,"invalid form scrolled into view");
                p.motor->steps->setText("1");
                p.offline->click();
                pump(80);
                check(!p.motor->error->isVisible() && controlBar->maximum()==normalRange,"error range restored");
            }
            controlBar->setValue(0);
            polarity(0);
            widget<QCheckBox>(w,"chkTileView")->setChecked(true);
            checkLayout();
            check(statusTable->horizontalScrollBar()->maximum()==0 && p.side->width()==360 && statusTable->isVisible(),"minimum width status pane");
            for(int row=0;row<statusTable->rowCount();++row) {
                auto cell=statusTable->cellWidget(row,0);
                check(cell->width()>=cell->sizeHint().width() && cell->height()>=cell->sizeHint().height(),
                      "status channel or pin clipped");
            }
            capture("05-tile-1280");
            const auto priorStatus=w.m_lblImagingStatus->text();
            w.m_lblImagingStatus->setText("缺少所选通道 / 触发顺序异常");
            capture("15-imaging-hint");
            verifyWidth();
            w.m_lblImagingStatus->setText(priorStatus);
            pump(30);
            acq->verticalScrollBar()->setValue(acq->verticalScrollBar()->maximum());
            capture("14-acquisition-scroll");
            verifyWidth();
            acq->verticalScrollBar()->setValue(0);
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
                    // No receiver session here. Closing the editor cannot enable measurement-only actions.
                    check(!w.m_editor && !w.m_isMeasuring && !w.m_chkRealtimeImaging->isEnabled() &&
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
        {
            const auto ini=temp.filePath("polarity.ini"), json=temp.filePath("polarity.json");
            auto seed=paf8::ControlConfig::makeDefault();
            seed.channels[7].activeLow=true;
            seed.switches.laser2=true;
            seed.channels[5].delayUs=25000; // Distinct Q phases for the dual-laser polarity fixture.
            ConfigStore::save(json,seed);
            auto panel=[&] {
                return std::make_unique<FpgaControlWorkspace>(json,std::make_shared<paf8::SimulatedPaf8Firmware>(),
                                                              true,paf8::enumerateSerialPorts,ini);
            };
            {
                auto first=panel();
                QSettings prefs(ini,QSettings::IniFormat);
                prefs.beginGroup("FpgaActiveLow");
                check(prefs.childKeys().size()==6,"six initial keys");
                for(auto key:{"DAQ","Motor1","Laser1_CLK","Laser1_Q","Laser2_CLK","Laser2_Q"})
                    check(prefs.value(key).toString()==(QString(key)=="DAQ"?"1":"0"),"canonical defaults");
            }
            write(ini,"[FpgaActiveLow]\nMotor1=0\nLaser1 CLK=1\nLaser1Q=1\nLaser2_CLK=0\nLaser2CLK=1\nLaser2_Q=0\n");
            {
                auto alias=panel();
                check(ChartTestAccess::plan(*alias->chart).config.at(2)==0x98,"aliases, canonical priority and JSON seed");
                QSettings prefs(ini,QSettings::IniFormat);
                check(!prefs.contains("FpgaActiveLow/Laser1_CLK") && !prefs.contains("FpgaActiveLow/Laser1_Q") &&
                      prefs.value("FpgaActiveLow/Laser1 CLK").toInt()==1 &&
                      prefs.value("FpgaActiveLow/DAQ").toInt()==1,"aliases not shadowed");
            }
            const QByteArray invalid="[FpgaActiveLow]\nDAQ=1,0\nMotor1=9\nLaser1_CLK=\nLaser1CLK=1\n"
                                     "Laser1_Q=abc\nLaser2_CLK=0\nLaser2_Q=1\n";
            write(ini,invalid);
            {
                auto bad=panel();
                auto log=bad->log->toPlainText();
                for(auto token:{"DAQ=1,0","Motor1=9","Laser1_CLK=","Laser1_Q=abc"})
                    check(log.contains(QString("[FpgaActiveLow] %1 非法，回退 0").arg(token)),"startup warning");
                bad->offline->click();
                check(ChartTestAccess::plan(*bad->chart).config.at(2)==0x40 && read(ini)==invalid,"invalid fallback/preservation");
                write(ini,"[FpgaActiveLow]\nDAQ=1\nMotor1=0\nLaser1_CLK=0\nLaser1_Q=1\nLaser2_CLK=0\nLaser2_Q=0\n");
                bad->motor->steps->setText("0");
                bad->offline->click();
                widget<QCheckBox>(*bad,"checkBuzzerAlertOnly")->click();
                const auto saved=ConfigStore::load(json);
                check(saved.channels[7].activeLow && saved.channels[4].activeLow && !saved.channels[6].activeLow &&
                      saved.motor.stepsPerCycle==1,"buzzer merges newest cache only");
                bad->motor->steps->setText("1");
                write(ini,"[broken\nDAQ=0\n");
                bad->offline->click();
                check(ChartTestAccess::plan(*bad->chart).config.at(2)==0x90 &&
                      bad->log->toPlainText().contains("读取失败"),"failed reload keeps cache");
            }
            const auto host=read(paimageSettingsPath());
            FpgaControlWorkspace sandbox(json,std::make_shared<paf8::SimulatedPaf8Firmware>(),true);
            sandbox.offline->click();
            check(read(paimageSettingsPath())==host && ChartTestAccess::plan(*sandbox.chart).config.at(2)==0x90,
                  "empty INI path isolation");
            std::cout<<"PASS INI migration, aliases, invalid, reload, buzzer and isolation"<<std::endl;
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
            auto verifyAlert=[&](bool uncertain) {
                w.resize(1280,768);
                p.refresh();
                pump(60);
                auto run=p.stop->parentWidget();
                check(p.alert->isVisible() && p.reset->isVisible()==uncertain && p.stop->isEnabled() &&
                      run->rect().contains(p.alert->geometry()) && (!uncertain || run->rect().contains(p.reset->geometry())) &&
                      w.childAt(p.stop->mapTo(&w,p.stop->rect().center()))==p.stop,"expanded run controls");
            };
            if(test=="takeover") verifyAlert(false);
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
                verifyAlert(true);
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
