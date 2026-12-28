static void splitOrder(){
    Rig r(200);
    for(int hz:{5,6,7,8,10,20,40})for(int mode:{0,1,2})for(int first:{0,1,2,3})for(int last:{0,1,2,3})
    test("split/hz/mode/first/close"+key({hz,mode,first+1,last+1}),[&]{
        Time old=1000000000/hz;
        r.plan=newRun(ms,old,1);if(!mode)r.plan->ack=0;
        atomic_store(&paf8::currentScan,r.plan);r.begin();
        int published=0,mixed=0;map<pair<int,Time>,int> truth;
        r.host->onMembers=[&](const auto& group){
            ++published;
            auto ref=truth.at({0,group[0]->first});
            for(auto& f:group)mixed+=truth.at({f->card,f->first})!=ref;
        };
        // A second training pulse keeps at least 11 published groups at slow external rates.
        const int warmup=hz<8&&!mode?1:0;
        for(int n=-warmup;n<=26;++n){
            Time t=3000000000LL+min(n,12)*old+max(n-12,0)*T;
            if(mode==2 && n==13){
                r.plan->end=t-ms;r.plan=newRun(t,T,2);atomic_store(&paf8::currentScan,r.plan);
            }
            for(int part:{0,1})for(int j=0;j<4;++j){
                int rank=part?last:first;
                int c=j==rank?0:j<rank?j+1:j;
                if(!c && n==12)continue;
                Time at=t+part*ms+j*1000;
                if(!part)truth[{c,at}]=n;
                r.feed({at,at,c,n+warmup-(!c&&n>12),n+warmup},part);
            }
        }
        r.host->endSession();r.host->onMembers={};
        cout<<"published="<<published<<" mixed="<<mixed;
        check(published>=11&&!mixed&&!r.host->sequenceSkewSnapshot().unresolvedFrames,"split order");
    });
}


static QString finalRound(const QString& dir,const scan::RoundSyncReport& row){
    auto names=QDir(dir).entryList({"*_scandata.md"},QDir::Files);
    check(names.size()==1,"directory reports");
    auto md=readFile(QDir(dir).filePath(names[0]));
    check(md.contains("时窗 8 ns，2 点，输入 32 bit")&&md.contains("逻辑目标 12，起始过滤 0，Count 1"),"header");
    const auto anchor=md.lastIndexOf(QString("起止 ns %1/").arg(row.begin));
    check(anchor>=0,"round anchor");
    const auto begin=md.lastIndexOf("同步状态 ",anchor);
    const auto end=md.indexOf("<!--",anchor);
    check(begin>=0 && end>anchor,"summary bounds");
    auto summary=md.mid(begin,end-begin);
    const auto& s=row.status;
    const auto passed=s.directPassedGroups+s.replayedGroups;
    check(row.terminal && s.sourceCandidates==passed+s.blockedConfirmedSkewGroups+
          s.droppedUnconfirmedTimeoutGroups+s.filteredOtherGroups &&
          passed==row.output->queued && passed==row.output->consumed,"ledger");
    check(summary.contains(QString("同步入队/消费/淘汰/未交付 %1/%1/0/0").arg(passed)) &&
          summary.contains(QString("其他过滤 %1/%2/%3/%4/%5/%6/%7，").arg(s.sourceCandidates)
              .arg(s.directPassedGroups).arg(s.replayedGroups).arg(s.blockedConfirmedSkewGroups)
              .arg(s.provenMismatchedGroups).arg(s.droppedUnconfirmedTimeoutGroups).arg(s.filteredOtherGroups)),
          "summary ledger");
    return summary;
}
static void edgeSave(int a,int b,int mode,int omit,bool automatic,int gap=12){
    QTemporaryDir d;AutoSaveRoundCoordinator co;Rig r(2,12,0,false);
    const Time old=1000000000/a,next=1000000000/b;
    r.plan=newRun(ms,old,1);if(!mode)r.plan->ack=0;
    atomic_store(&paf8::currentScan,r.plan);
    int count=0,timeout=0,published=0,mixed=0;
    r.boundarySink=[&](const auto& e){
        if(e.kind==PhysicalRoundEvent::Kind::TimeoutBoundary)++timeout;
        if(e.kind!=PhysicalRoundEvent::Kind::CountBoundary)return;
        ++count;
        if(automatic)check(co.commitBoundary(e.measurementSession,e.roundGeneration,
            AutoSaveBoundaryKind::Count,"edge").committed,"auto Count");
    };
    if(automatic)setupAuto(r,co,d.path());else r.save(d.path());
    map<pair<int,Time>,int> truth;
    r.host->onMembers=[&](const auto& group){
        ++published;
        auto ref=truth.at({0,group[0]->first});
        for(auto& f:group)mixed+=truth.at({f->card,f->first})!=ref;
    };
    for(int n=1;n<=18;++n){
        Time t=3000000000LL+min(n,gap)*old+max(n-gap,0)*next;
        if(n==gap+1 && mode==2){
            r.plan->end=t-ms;r.plan=newRun(t,next,2);atomic_store(&paf8::currentScan,r.plan);
        }
        for(int j=0;j<4;++j){
            int c=(omit+j)%4;
            if(n==gap && c==omit)continue;
            auto at=t+j*1000;truth[{c,at}]=n;
            r.feed({at,at,c,n-(n>gap&&c==omit),n});
        }
    }
    r.finish();
    auto s=r.host->sequenceSkewSnapshot();
    cout<<"published="<<published<<" mixed="<<mixed<<" unresolved="<<s.unresolvedFrames<<" count="<<count;
    check(!mixed && published==gap-1-(!mode?(a<=7?2:a<=10?1:0):0) && !s.unresolvedFrames &&
          count==1 && !timeout && !r.errors && s.detected,"physical output");
    auto& rows=P::ledger(*r.host);
    check(rows.at(0).status.sourceCandidates+rows.at(1).status.sourceCandidates==s.sourceCandidates &&
          s.sourceCandidates==uint64_t(r.candidates),"candidate conservation");
    for(int gen:{0,1}){
        const auto dir=automatic?co.resolveRound(r.session,gen).directory:d.path();
        auto& row=rows.at(gen);
        auto md=finalRound(dir,row);
        check(md.contains("本圈未完整 1")&&md.contains("成像输入 未完整"),"imaging");
        if(!gen){
            check(md.contains(QString("卡 %1 共同位置缺口 %2..%2 ").arg(omit+1).arg(gap-1)) &&
                  md.count("共同位置缺口")==1 && row.lastReliable==gap-2,"position gap");
            if(gap==12)check(md.startsWith("同步状态 2")&&!md.contains("参考卡")&&!md.contains("偏移")&&
                md.contains(QRegularExpression("锁定 ns [0-9]+/0，")),"lock attribution");
        }else check(!md.contains("共同位置缺口")&&md.startsWith("同步状态 3"),"second round");
        for(int c=0;c<4;++c){
            vector<int> wanted;
            for(int n=gen?13:1;n<=(gen?18:12);++n)if(c!=omit||n!=gap)wanted.push_back(n);
            for(int ch:{0,1})verify(dir,c,ch,wanted,2,automatic?0:gen);
            check(md.contains(QString("卡 %1 完整帧（含起始，截至封卡） %2，正式 A/B %2，").arg(c+1).arg(wanted.size())),
                  "official rows");
        }
    }
}
static void tailControl(int delay,bool stop,bool poll){
    QTemporaryDir d;Rig r(2,12,0,false);
    const Time old=stop?100*ms:T;
    r.plan=newRun(ms,old,1);atomic_store(&paf8::currentScan,r.plan);
    r.save(d.path());vector<int> published;
    r.host->onPushSync=[&](int seq){published.push_back(seq);};
    for(int i=1;i<=12;++i)r.pulse(i,i*old,0,i==12?3:-1);
    auto at=12*old+delay*ms;
    r.feed({at,at,3,12,stop?13:12});
    check(published.size()==11,"disputed head was emitted");
    if(poll)r.host->pollPhysicalRoundTimeout(r.now=at+4*old+1);
    if(!stop)for(int i=13;i<=18;++i)r.pulse(i,i*old);
    r.finish();
    auto s=r.host->sequenceSkewSnapshot();
    check(published.size()==(stop?11u:18u) && s.unresolvedFrames==unsigned(stop) &&
          !r.errors && !s.detected && !r.host->hasPendingSyncAdmission(),"stop or late recovery");
    for(int i=0;i<int(published.size());++i)check(published[i]==i+1,"replay order");
    auto& row=P::ledger(*r.host).at(0);auto md=finalRound(d.path(),row);
    check(row.lastReliable==(stop?10:11) && md.contains(stop?"同步状态 2，本圈未完整 1":"同步状态 0，本圈未完整 0") &&
          md.contains(stop?"成像输入 未完整":"成像输入 已核对"),"control summary");
    for(int c=0;c<4;++c)for(int ch:{0,1}){
        vector<int> wanted;
        for(int i=1;i<=12-int(stop&&c==3);++i)wanted.push_back(i);
        verify(d.path(),c,ch,wanted,2);
        if(!stop)verify(d.path(),c,ch,{13,14,15,16,17,18},2,1);
    }
}
static void r10(){
    for(bool poll:{false,true})test("unproved stop"+key({poll}),[&]{tailControl(25,true,poll);});
    for(int delay:{6,13})test("real delay"+key({delay}),[&]{tailControl(delay,false,false);});
    splitOrder();
    for(auto [a,b]:vector<pair<int,int>>{{40,40},{5,40},{6,40},{7,40},{8,40},{10,40},{20,40},{40,80},{40,200}})
    for(int mode:{0,1,2})for(int c=0;c<4;++c)for(bool automatic:{false,true})
        test("edge/hz/mode/card/auto"+key({a,b,mode,c+1,automatic}),[&]{edgeSave(a,b,mode,c,automatic);});
    for(int mode:{0,1,2})test("inside"+key({mode}),[&]{edgeSave(10,40,mode,0,false,7);});
}
