void stress() {
    QTemporaryDir root;root.setAutoRemove(false);
    Capture a(root.path(),1,0);
    int n=int(a.output.normalizerSnapshot().recentDecisionCacheCapacity)+2;
    checkThat(n>8192);
    QStringList dirs;
    for(int i=0;i<n;++i)dirs<<QString::number(10000+i);
    a.save(dirs);
    scan::holdWriter=true;
    Board board;
    auto start=board.start(971,2*n);
    for(int i=0;i<n;++i)a.send(i+1,start+1000000LL*(i+1));
    board.finish();
    a.finish();
    Capture next(root.filePath("relisten"),1,0);
    next.save({"001"});
    next.send(1,1);
    next.finish();
    std::cout<<"held n="<<n<<" backlog="<<scan::peak<<" queueFull="<<a.output.stats().saveQueueFull
        <<" ingest_ms="<<(ScanRun::now()-start)/1000000<<" root="<<root.path().toStdString()<<"\n";
    scan::holdWriter=false;
    checkThat(scan::drain(1800000));
    next.expect("001","## 最终摘要");
    for(auto& d:dirs){
        auto text=a.text(d);
        checkThat(text.contains("runId=971 DONE"));
        checkThat(text.count("## 最终摘要")==1 && text.count("正式 A/B 1，")==4);
    }
    std::cout<<"PASS reread="<<n<<" elapsed_ms="<<(ScanRun::now()-start)/1000000<<"\n";
}
