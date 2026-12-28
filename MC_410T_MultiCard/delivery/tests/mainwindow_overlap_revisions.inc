// Included in rawSessionReplay: one real UDP measurement, one card, B=4.
// Hold old callbacks without blocking the acquisition or frontend threads.
using State = paimage::RingReconProgressState;
const auto startImage = [&] {
    w.m_chkRealtimeImaging->setChecked(true);
    waitFor([&]{return w.m_imagingServiceReady.load();},"real overlap FBP service Ready");
    return w.m_preparedImageRevision;
};
const auto pngDir = [&](int r) { return QDir(QDir(expected.at(r).dir).filePath("recon_png")); };
const auto terminalFiles = [&](int r) {
    return pngDir(r).entryList({"*_session*_round*_frame*.png"},QDir::Files);
};
const auto sendRound = [&](int r) {
    if (r) enter(session,r);
    expected.back().expectedL=14;
    expected.back().variable=true;
    prefix(next);
    for (int i=0;i<14;++i) emitTrigger(next++,true);
    waitFor([&]{
        const auto s=w.m_roundUi.snapshot();
        return s.previewRound==paimage::RoundIdentity{session,std::uint64_t(r)} &&
               s.reconProgress.accumulated==(r?3:2) && s.reconProgress.inputEnded &&
               s.reconProgress.pendingRows==0 && s.reconProgressState==State::Complete &&
               !s.previewGateClosed;
    },"exact P drains the expected number of blocks before any cap");
};
const auto tail = [&](int r) {
    emitTrigger(next++,true);
    waitFor([&]{return deferred->gates.load()==r+1;},"P+1 generated a gate callback");
    check(deferred->validGate.load(),"unexpected raw threshold or gate order before injection");
};
const auto timeout = [&](int r) {
    waitFor([&]{return net.physicalRoundSnapshot().timeoutBoundaryResets==quint64(r+1) &&
                      !w.m_roundUi.snapshot().previewRound.valid();},"real idle boundary");
};
const auto oldRev=startImage();
w.m_testHoldRingTerminal=true;
sendRound(0);
waitFor([&]{return bool(w.m_testReleaseRingTerminal);},"hold old terminal");
auto oldTerminal=std::exchange(w.m_testReleaseRingTerminal,{});
tail(0);
check(deferred->old==paimage::RoundIdentity{session,0} && deferred->threshold==14 &&
      !w.m_roundUi.snapshot().previewGateClosed,"actual old gate withheld");
TriggerGroupConstPtr firstFrame, lastFrame;
{
    std::lock_guard<std::mutex> lock(deferred->mutex);
    firstFrame=deferred->first;
    lastFrame=deferred->last;
}
check(firstFrame && lastFrame && firstFrame->frontendFilterRevision==oldRev &&
      lastFrame->frontendFilterRevision==oldRev,"captured real prefix and target frames");
timeout(0);
w.m_chkRealtimeImaging->setChecked(false);
waitFor([&]{return !w.m_imagingController->hasActiveService();},"release old service only");
auto& dialog=*w.m_ringConfigDialog;
widget<QSpinBox>(dialog,"ringTotalAlines")->setValue(12);
widget<QSpinBox>(dialog,"ringScanOverlapAlines")->setValue(2);
QString why;
check(dialog.applyConfig(&why) && w.m_acquisitionRoundPlan.logicalTriggers==14,
      "accept second valid same-P split");
const auto rev=startImage();
check(rev>oldRev && w.m_expectedImageBlocks==3 && !dialog.hasPendingMeasurementConfig() &&
      net.physicalRoundSnapshot().measurementSession==session && net.isSaving() &&
      !first.commandAvailable(),"new imaging revision, continuous raw measurement");

w.m_testHoldRingTerminal=true;
sendRound(1);
waitFor([&]{return bool(w.m_testReleaseRingTerminal);},"hold new terminal for attribution");
const auto old=w.m_ringRoundDirection.find({session,0});
const auto fresh=w.m_ringRoundDirection.find({session,1});
check(old && fresh && old->window.revision==oldRev && old->window.skipTriggers==6 &&
      old->window.reconTriggers==8 && fresh->window.revision==rev &&
      fresh->window.skipTriggers==2 && fresh->window.reconTriggers==12,"frozen window history");
const auto before=w.m_imagingBypass->snapshot().accepted;
const auto checkNew=[&] {
    const auto ui=w.m_roundUi.snapshot();
    check(ui.previewRound==paimage::RoundIdentity{session,1} && !ui.previewGateClosed &&
          ui.reconProgressState==State::Complete && ui.reconProgress.expected==3 &&
          ui.reconProgress.accumulated==3 && w.m_imagingBypass->snapshot().accepted==before,
          "late event polluted new progress, gate or input queue");
    std::lock_guard<std::mutex> lock(w.m_ringAssemblerMutex);
    const auto it=w.m_terminalPngTargets.find({session,1});
    check(it!=w.m_terminalPngTargets.end() && it->second.revision==rev && it->second.submitIndex &&
          QDir(it->second.target.directory)==pngDir(1),"new PNG target ownership changed");
};
checkNew();
for (const auto& frame : {firstFrame,lastFrame}) {
    check(deferred->feed(frame)==ImagingSubmitResult::ServiceNotReady,"late old frame admitted");
    checkNew();
}
deferred->gate(deferred->old,deferred->threshold);
checkNew();
oldTerminal();
pump(50);
checkNew();
check(terminalFiles(1).isEmpty(),"old terminal wrote to new directory");
std::exchange(w.m_testReleaseRingTerminal,{})();
tail(1);
waitFor([&]{return terminalFiles(1).size()==2;},"new terminal was not delivered");
check(w.m_roundUi.snapshot().previewGateClosed &&
      w.m_roundUi.snapshot().reconProgressState==State::Complete,"matched raw cap must map to 12");
timeout(1);
std::cout<<"PASS same session="<<session<<" P=14 B=4 old revision="<<oldRev
         <<" S=6 R=8 new revision="<<rev<<" S=2 R=12, late frames/gate/terminal isolated"<<std::endl;

for (int r=2;r<=4;++r) {
    sendRound(r);
    tail(r);
    const auto ui=w.m_roundUi.snapshot();
    check(ui.previewGateClosed && ui.reconProgressState==State::Unconfirmed,
          "contradictory notification confirmed completion");
    timeout(r);
    check(w.m_roundUi.snapshot().reconProgressState==State::Unconfirmed,
          "timeout erased contradictory cap");
    std::cout<<"PASS round="<<r<<" injected threshold="<<(r==2?12:r==3?13:15)
             <<" Unconfirmed before and after timeout"<<std::endl;
}
stops.append(stopRaw(false));
check(recorder->flush(),"flush PNG provenance");
QFile events(QDir(recorder->runDirectory()).filePath("events.jsonl"));
check(events.open(QIODevice::ReadOnly),"read PNG provenance");
int intents[2]{},saved=0;
while (!events.atEnd()) {
    const auto event=QJsonDocument::fromJson(events.readLine()).object();
    const auto f=event["fields"].toObject();
    const auto msg=event["message"].toString();
    if (f["measurementSession"].toString()!=QString::number(session)) continue;
    const auto generation=f["roundGeneration"].toString();
    if (generation!="0" && generation!="1") continue;
    const int r=generation.toInt();
    if (msg=="ring_image_intent") {
        check(f["revision"].toString()==QString::number(r?rev:oldRev) &&
              f["skipTriggers"].toInt()==(r?2:6) && f["reconTriggers"].toInt()==(r?12:8) &&
              f["result"]=="bound" && QDir(f["directory"].toString())==pngDir(r),
              "wrong PNG intent revision/window/directory");
        ++intents[r];
    }
    if (msg=="ring_final_png_saved") {
        check(QDir(f["directory"].toString())==pngDir(r),"terminal crossed directories");
        if (r==1) ++saved;
    }
}
check(intents[0]==1 && intents[1]==1 && saved==1 && terminalFiles(1).size()==2,
      "missing or duplicate terminal ownership receipt");
for (const auto& file:terminalFiles(1))
    check(file.contains("_round1_frame") && !QImage(pngDir(1).filePath(file)).isNull(),
          "new PNG identity or decode");
std::cout<<"PASS PNG intents and decoded new pair, no cross-revision write"<<std::endl;
