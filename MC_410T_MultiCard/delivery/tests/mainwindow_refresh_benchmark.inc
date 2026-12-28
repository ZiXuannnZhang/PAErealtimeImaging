            // Same paced UDP stream for both rates, independent of GUI event processing.
            check(w.m_displayInterval==setting("--rate","1").toInt() && w.m_displayEnabled,"benchmark rate");
            widget<QCheckBox>(w,"chkTileView")->setChecked(combined);
            if (combined) {
                w.m_chkRealtimeImaging->click();
                waitFor([&]{return w.m_imagingServiceReady.load();},"benchmark real FBP ready");
            }
            check(w.m_isTileView==combined && net.isSaving()==combined,"benchmark mode");
            pump(200);
            const auto cpu=[] {
                FILETIME start,end,kernel,user;
                check(GetProcessTimes(GetCurrentProcess(),&start,&end,&kernel,&user),"process CPU");
                auto ticks=[](FILETIME t){return (quint64(t.dwHighDateTime)<<32)+t.dwLowDateTime;};
                return (ticks(kernel)+ticks(user))/10000.;
            };
            const auto initial=cpu();
            const auto ticks=w.m_displayTickCount;
            QElapsedTimer elapsed;
            elapsed.start();
            std::vector<double> latency;
            const int frames=logical+controls;
            auto sender=std::async(std::launch::async,[&] {
                for (int i=0;i<frames;++i) {
                    while(elapsed.elapsed()<i*25) QThread::msleep(1);
                    const auto sent=elapsed.nsecsElapsed();
                    QMetaObject::invokeMethod(&w,[&,sent] {
                        latency.push_back((elapsed.nsecsElapsed()-sent)/1.e6);
                    },Qt::QueuedConnection);
                    for (int c=0;c<count;++c) packets(c,i+1,i+1,false);
                }
            });
            while (sender.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready) {
                QApplication::processEvents();
                QThread::msleep(1);
            }
            sender.get();
            pump(100);
            const auto percent=(cpu()-initial)*100/elapsed.elapsed()/QThread::idealThreadCount();
            check(int(latency.size())==frames,"GUI probes complete");
            std::sort(latency.begin(),latency.end());
            for (int c=0;c<(combined?4:1);++c)
                for (int lane=0;lane<(combined?2:1);++lane)
                    check(w.m_plotsFrequency[c][lane]->graph(0)->dataCount()>0,"live waveform data");
            const auto stats=net.getAllCardStats();
            check(stats.size()==4,"four card statistics");
            const auto blocks=combined?w.m_imagingBypass->snapshot().blocksSubmitted:0;
            const auto draws=w.m_displayTickCount-ticks;
            QElapsedTimer stop;
            stop.start();
            mouse(widget<QPushButton>(w,"btnStartMeasure"));
            for (int c=0;c<count;++c) cards[c]->expectCommand(paimage::stopCommand());
            const auto stopMs=stop.nsecsElapsed()/1.e6;
            check(!w.m_isMeasuring && !net.isSaving(),"benchmark STOP");
            w.onStartListenClicked();
            waitFor([&]{return !w.m_netController;},"benchmark writers closed");
            QDirIterator files(root.path(),{"*.dat"},QDir::Files,QDirIterator::Subdirectories);
            qint64 bytes=0;
            while (files.hasNext()) { files.next(); bytes+=files.fileInfo().size(); }
            std::cout<<"BENCH rate="<<w.m_displayInterval<<" combined="<<combined<<" cpuPct="<<percent
                     <<" cpuThreads="<<QThread::idealThreadCount()<<" uiP95ms="<<latency[frames*95/100]<<" uiMaxMs="<<latency.back()
                     <<" stopMs="<<stopMs<<" ticks="<<draws<<" blocks="<<blocks<<" bytes="<<bytes;
            for (auto &card:stats) std::cout<<" complete/partial="<<card.triggersComplete<<"/"<<card.triggersPartial;
            std::cout<<std::endl;
            for (auto &card:stats)
                check(card.triggersComplete+card.triggersPartial>=quint64(logical),"benchmark stream received");
            check(draws>0 && (!combined || (blocks>0 && bytes>0)),"display, image and save workload");
