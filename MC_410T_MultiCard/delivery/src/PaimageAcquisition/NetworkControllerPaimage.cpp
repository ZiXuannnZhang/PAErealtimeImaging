#include "DiagnosticStorage.h"
#include <QStorageInfo>
#include "NetworkController.h"
#include "StartupPolicy.h"
#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QUuid>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <QSysInfo>

namespace {
QJsonObject syncFields(const paimage::CardSequenceSkewSnapshot& s) {
    QJsonArray offsets,samples;
    for (int c=0;c<s.cardCount;++c) {
        offsets.append(s.cardObserved[c] ? QJsonValue(s.offsetFromReference[c]) : QJsonValue(QJsonValue::Null));
        samples.append(s.cardObserved[c] ? QJsonValue(s.sampleTriggerSeq[c]) : QJsonValue(QJsonValue::Null));
    }
    return {{"syncAdmissionState",int(s.state)},{"crossCardSeqSkewDetected",s.detected},
        {"crossCardSeqSkewOffsets",offsets},{"sampleTriggerSeq",samples},{"referenceCard",s.referenceCard},
        {"periodSource",int(s.periodSource)},{"trustedPeriodNs",s.trustedPeriodNs},
        {"measurementSession",QString::number(s.measurementSession)},{"detectedRoundGeneration",qint64(s.detectedRoundGeneration)},
        {"firstSuspicionNs",s.firstSuspicionNs},{"detectedAtNs",s.detectedAtNs},{"cohortsEvaluated",qint64(s.cohortsEvaluated)},
        {"sourceCandidates",qint64(s.sourceCandidates)},{"directPassedGroups",qint64(s.directPassedGroups)},
        {"replayedGroups",qint64(s.replayedGroups)},{"blockedConfirmedSkewGroups",qint64(s.blockedConfirmedSkewGroups)},
        {"provenMismatchedGroups",qint64(s.provenMismatchedGroups)},{"filteredOtherGroups",qint64(s.filteredOtherGroups)},
        {"droppedUnconfirmedTimeoutGroups",qint64(s.droppedUnconfirmedTimeoutGroups)},
        {"peakHeldGroups",qint64(s.peakHeldGroups)},{"maxReplayDelayNs",s.maxReplayDelayNs},
        {"maxFirstToPublishDelayNs",s.maxFirstToPublishDelayNs},{"syncEvictedFrames",qint64(s.syncEvictedFrames)},
        {"unresolvedFrames",qint64(s.unresolvedFrames)}};
}
QJsonObject processorTopology(){
    DWORD bytes=0;GetLogicalProcessorInformationEx(RelationProcessorCore,nullptr,&bytes);
    std::vector<unsigned char> storage(bytes);
    if(!bytes||!GetLogicalProcessorInformationEx(RelationProcessorCore,
        reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(storage.data()),&bytes))
        return {{"status","unknown"},{"error",int(GetLastError())}};
    QJsonArray cores;
    for(DWORD offset=0;offset<bytes;){
        const auto info=reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(storage.data()+offset);
        if(!info->Size||offset+info->Size>bytes)return {{"status","unknown"},{"error","invalid topology record"}};
        QJsonArray groups;
        for(WORD g=0;g<info->Processor.GroupCount;++g)groups.append(QJsonObject{
            {"group",info->Processor.GroupMask[g].Group},
            {"logicalMaskHex",QString::number(quint64(info->Processor.GroupMask[g].Mask),16)}});
        cores.append(QJsonObject{{"coreIndex",cores.size()},{"groups",groups}});offset+=info->Size;
    }
    return {{"status","known"},{"cores",cores}};
}
QJsonArray interfaceIdentity(const std::string& localIp){
    QJsonArray result;ULONG bytes=16*1024;std::vector<unsigned char> storage(bytes);ULONG status=ERROR_BUFFER_OVERFLOW;
    for(int attempt=0;attempt<3&&status==ERROR_BUFFER_OVERFLOW;++attempt){storage.resize(bytes);status=GetAdaptersAddresses(AF_INET,GAA_FLAG_INCLUDE_PREFIX,nullptr,reinterpret_cast<PIP_ADAPTER_ADDRESSES>(storage.data()),&bytes);}
    if(status!=NO_ERROR){result.append(QJsonObject{{"status","unknown"},{"api","GetAdaptersAddresses"},{"error",int(status)}});return result;}
    for(auto adapter=reinterpret_cast<PIP_ADAPTER_ADDRESSES>(storage.data());adapter;adapter=adapter->Next){bool match=localIp.empty();QJsonArray addresses;for(auto u=adapter->FirstUnicastAddress;u;u=u->Next){char text[INET_ADDRSTRLEN]{};auto in=reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);InetNtopA(AF_INET,&in->sin_addr,text,sizeof(text));addresses.append(text);if(localIp==text)match=true;}if(!match)continue;
        QJsonObject o{{"status","known"},{"interfaceIndex",int(adapter->IfIndex)},{"interfaceLuid",QString::number(quint64(adapter->Luid.Value))},{"adapterGuid",QString::fromLatin1(adapter->AdapterName?adapter->AdapterName:"")},{"friendlyName",adapter->FriendlyName?QString::fromWCharArray(adapter->FriendlyName):QString("unknown")},{"description",adapter->Description?QString::fromWCharArray(adapter->Description):QString("unknown")},{"receiveLinkSpeed",QString::number(quint64(adapter->ReceiveLinkSpeed))},{"transmitLinkSpeed",QString::number(quint64(adapter->TransmitLinkSpeed))},{"localIPv4",addresses}};result.append(o);}
    if(result.isEmpty())result.append(QJsonObject{{"status","unknown"},{"error","bound address did not map to an adapter"}});return result;
}
}

QString NetworkController::lookupAutoSaveRoundDirectory(quint64 measurementSession, quint64 roundGeneration) const
{
    return m_autoSaveCoordinator.peekRoundDirectory(measurementSession, roundGeneration);
}

bool NetworkController::createPaimageBackend(QString& error){
    paimage::Backend::Settings settings;
    // Single configuration source: AcqConfig.startupIdleMs decides the
    // startup admission policy actually passed to the receiver; the identity
    // below records both the requested policy and the effective value.
    const auto timestampMode=static_cast<paimage::SocketTimestampMode>(
        qBound(0,m_config.socketTimestampMode,3));
    settings.acquisition={m_config.nCards,m_config.samplesPerTrig(),m_config.bitsPerChannel,
                          m_config.startupIdleMs,timestampMode};
    settings.logicalTriggersPerRound=static_cast<std::uint64_t>(m_config.logicalTriggersPerRound);
    settings.physicalRoundTimeoutSec=m_physicalRoundTimeoutSec;
    settings.startupFilterTriggerCount=m_startupFilterTriggerCount;
    settings.disableCountBoundary=m_disableCountBoundary;
    settings.frontendImagingGateClosedSink=m_frontendImagingGateClosedSink;
    settings.normalizerObserver=[this](const paimage::PhysicalRoundEvent& event){
        const QString message=QString::fromLatin1(paimage::physicalRoundEventName(event.kind));
        const QJsonObject fields{
            {"measurementSession",QString::number(event.measurementSession)},
            {"roundGeneration",QString::number(event.roundGeneration)},
            {"triggerSeq",static_cast<int>(event.triggerSeq)},
            {"physicalTriggerSeq",static_cast<int>(event.triggerSeq)},
            {"basis",QString::fromStdString(event.basis)},
            {"state",QString::fromLatin1(paimage::physicalRoundStateName(event.state))},
            {"configuredLogicalTriggersPerRound",QString::number(event.configuredLogicalTriggersPerRound)},
            {"physicalDistinctObserved",QString::number(event.physicalDistinctObserved)},
            {"operationalControlFiltered",QString::number(event.operationalControlFiltered)},
            {"logicalDistinctAccepted",QString::number(event.logicalDistinctAccepted)},
             {"countBoundaryResets",QString::number(event.countBoundaryResets)},
             {"timeoutBoundaryResets",QString::number(event.timeoutBoundaryResets)},
             {"currentLogicalDistinctCount",QString::number(event.currentLogicalDistinctCount)},
             {"startupFilterTriggerCount",QString::number(event.startupFilterTriggerCount)},
             {"disableCountBoundary",event.disableCountBoundary},
             {"policyRevision",QString::number(event.policy.revision)},
             {"plannedAlines",event.policy.totalAlines},
             {"plannedChannels",event.policy.channelCount},
             {"currentPhysicalDistinctCount",QString::number(event.currentPhysicalDistinctCount)},
             {"currentStartupFilteredCount",QString::number(event.currentStartupFilteredCount)},
             {"lastCompletedPhysicalDistinctCount",QString::number(event.lastCompletedPhysicalDistinctCount)},
             {"lastCompletedStartupFilteredCount",QString::number(event.lastCompletedStartupFilteredCount)},
             {"physicalRoundTimeoutResetSec",event.timeoutResetSec},
            {"physicalRoundTimeoutEnabled",event.physicalRoundTimeoutEnabled},
            {"physicalRoundTimeoutSource","AcquisitionRoundPlan.timeoutSec"},
            {"assemblyTimeoutIsNotRoundBoundary",true},
            {"idleDurationNs",QString::number(event.idleDurationNs)},
            {"configuredTimeoutNs",QString::number(event.configuredTimeoutNs)},
            {"lastDistinctTriggerSeq",event.hasLastDistinctTriggerSeq
                 ? QJsonValue(static_cast<int>(event.lastDistinctTriggerSeq)) : QJsonValue()},
            {"nextVisibleTriggerSeq",event.hasNextVisibleTriggerSeq
                 ? QJsonValue(static_cast<int>(event.nextVisibleTriggerSeq)) : QJsonValue()},
            {"firstVisibleFilterMode",event.startupFilterTriggerCount > 0},
            {"filterLayer","paimage-host-output"},
            {"packetLossAccounting","unchanged"},
            {"filterClassification","software-operational"},
            {"filterIsNotNetworkLoss",true},
            {"acceptedControlInvisibleRisk",
             event.startupFilterTriggerCount > 0
                 ? "startup-filter-may-consume-visible-scan"
                 : "none"}};
        recordDiagnosticEvent(QStringLiteral("paimage.round"),message,
                              DiagnosticRecorder::Severity::Info,fields);
        if(m_physicalRoundBoundarySink)m_physicalRoundBoundarySink(event);
    };
    settings.localIp=m_config.localBindIP;
    for(const auto& ip:m_targetIPs)settings.targets.push_back(ip.toStdString());
    std::vector<DataProcessor*> processors;std::vector<FileSaver*> savers;
    for(auto& p:m_processors)processors.push_back(p.get());
    for(auto& s:m_savers)savers.push_back(s.get());
    try{
        const QString id=QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString traceRoot=QDir(QCoreApplication::applicationDirPath()).filePath("paimage-traces");
        const QString tracePath=QDir(traceRoot).filePath(id);
        const bool detailed=m_paimageDiagnosticDeadlineNs>paimage::SocketReceiver::now();
        m_paimageTracePath=tracePath;
        bool diagnosticDiskReady=false;
        try {
            if(!QDir().mkpath(traceRoot)) throw std::runtime_error("trace root creation failed");
            if(detailed && !m_paimageDetailLease){
                auto detail=std::make_unique<QLockFile>(QDir(traceRoot).filePath(".detail.lock"));
                detail->setStaleLockTime(0);
                if(detail->tryLock(0))m_paimageDetailLease=std::move(detail);
            }
            const bool hasDetailLease=bool(m_paimageDetailLease);
            const auto retained=diagnostic_storage::pruneTraces(traceRoot,
                detailed&&hasDetailLease?diagnostic_storage::DetailedReserve:0);
            if(!QDir().mkpath(tracePath)) throw std::runtime_error("trace directory creation failed");
            m_paimageTraceLease=std::make_unique<QLockFile>(QDir(tracePath).filePath(".active.lock"));
            m_paimageTraceLease->setStaleLockTime(0);
            if(!m_paimageTraceLease->tryLock(0)) throw std::runtime_error("trace lease unavailable");
            diagnosticDiskReady=true;
            if(detailed && (!hasDetailLease || !retained ||
                            *retained>diagnostic_storage::TraceQuota-diagnostic_storage::DetailedReserve))
                throw std::runtime_error("detailed quota unavailable (active/exporting diagnostics)");
            const auto free=QStorageInfo(tracePath).bytesAvailable();
            if(detailed && free>=0 && free<diagnostic_storage::DetailedReserve+256*diagnostic_storage::MiB)
                throw std::runtime_error("insufficient space for detailed diagnostics");
            if(detailed && m_config.diagnosticTraceEnabled)
                m_paimageTrace=std::make_unique<paimage::TraceWriter>(std::filesystem::path(tracePath.toStdWString()));
            if(detailed && m_config.diagnosticLevel>=1) {
                m_paimageTiming=std::make_unique<paimage::TimingWriter>(std::filesystem::path(tracePath.toStdWString()));
                m_paimageLoopLog=std::make_unique<paimage::LoopLog>(std::filesystem::path(tracePath.toStdWString()));
            }
        } catch(const std::exception &e) {
            m_paimageTrace.reset();m_paimageTiming.reset();m_paimageLoopLog.reset();
            recordDiagnosticEvent("paimage.lifecycle","detailed_diagnostics_unavailable",
                DiagnosticRecorder::Severity::Warning,{{"reason",QString::fromUtf8(e.what())}});
            if(detailed)emit statusMessage(QStringLiteral("详细诊断未启用，继续记录日常日志：%1").arg(QString::fromUtf8(e.what())));
        }
        QJsonArray targets;for(const auto& ip:m_targetIPs)targets.append(ip);
        QJsonObject identity{{"runId",id},{"backendId","paimage-receiver-diagnostics"},{"schemaVersion",3},
            {"wallAnchorMs",double(QDateTime::currentMSecsSinceEpoch())},{"monotonicAnchorNs",QString::number(paimage::SocketReceiver::now())},
            {"cpuTopology",processorTopology()},{"affinityRequested",false},{"diagnosticTraceEnabled",bool(m_paimageTrace)},
            {"diagnosticLevel",m_config.diagnosticLevel},{"timingEnabled",bool(m_paimageTiming)},{"loopLogEnabled",bool(m_paimageLoopLog)},
            {"detailDeadlineNs",QString::number(m_paimageDiagnosticDeadlineNs)},
            {"diagnosticModes",QJsonObject{{"0","daily summaries; raw trace is independently opt-in"},{"1","detailed timing and receive windows"},{"2","legacy alias of detailed application diagnostics"}}},
            {"listenId",m_diagnosticListenId},{"configId",m_currentConfigId},{"samples",m_config.samplesPerTrig()},
            {"bits",m_config.bitsPerChannel},{"cards",m_config.nCards},{"dataPort",8001},{"feedbackPort",8000},
             {"configuredLogicalTriggersPerRound",m_config.logicalTriggersPerRound},
             {"logicalRoundConfigSource","AcquisitionRoundPlan.logicalTriggers (A/C); AcquisitionParams fallback without valid ring geometry"},
             {"physicalRoundFilterPolicy","configurable-startup-operational"},
             {"startupFilterTriggerCount",QString::number(m_startupFilterTriggerCount)},
             {"disableCountBoundary",m_disableCountBoundary},
             {"physicalRoundTimeoutResetSec",m_physicalRoundTimeoutSec},
            {"physicalRoundTimeoutEnabled",m_physicalRoundTimeoutSec>0.0},
            {"physicalRoundTimeoutSource","AcquisitionRoundPlan.timeoutSec"},
            {"assemblyTimeoutIsNotRoundBoundary",true},
            {"targets",targets},{"startupPolicy",m_config.startupIdleMs>0?"legacy":"bypass"},
            {"socketTimestampMode",paimage::socketTimestampModeName(timestampMode)},
            {"socketTimestampDefaultOff",timestampMode==paimage::SocketTimestampMode::Off},
            {"startupIdleMsRequested",m_config.startupIdleMs>0?1000:0},
            {"startupIdleMsEffective",m_config.startupIdleMs},
            {"localBindIP",QString::fromStdString(m_config.localBindIP)},
            {"interfaces",interfaceIdentity(m_config.localBindIP)},{"osVersion",QSysInfo::prettyProductName()},
            {"processId",double(QCoreApplication::applicationPid())},{"receiverThreadIdStatus","recorded in timing thread-life records"},
            {"driverProviderVersionStatus","unknown unless Windows adapter APIs expose it; system capture manifest retains tool output"}};
        if(diagnosticDiskReady) {
            QFile metadata(QDir(tracePath).filePath("run-config.json"));
            const auto bytes=QJsonDocument(identity).toJson();
            if(!metadata.open(QIODevice::WriteOnly)||metadata.write(bytes)!=bytes.size()||!metadata.flush()){
                m_paimageTrace.reset();m_paimageTiming.reset();m_paimageLoopLog.reset();
                recordDiagnosticEvent("paimage.lifecycle","diagnostic_metadata_write_failed",DiagnosticRecorder::Severity::Warning);
            }
        }
        m_paimage=std::make_unique<paimage::Backend>(settings,processors,savers,m_paimageTrace.get(),m_paimageTiming.get(),m_paimageLoopLog.get());
        // Backend/CONFIG replacement restores the last accepted policy to an
        // empty source. It does not freeze that policy at CONFIG send time.
        auto plan = m_latestAcquisitionPlan;
        if (!plan.acceptedRevision) {
            if (plan.logicalTriggers != m_config.logicalTriggersPerRound)
                plan.totalAlines = plan.channelCount = 0;
            plan.logicalTriggers = m_config.logicalTriggersPerRound;
            plan.timeoutSec = m_physicalRoundTimeoutSec;
            plan.startupControls = m_startupFilterTriggerCount;
            plan.disableCount = m_disableCountBoundary;
        }
        stageAcquisitionRoundPlan(plan);
        // Normalized LogicalScan save stamps are resolved by physical round
        // identity.  This is installed before listen/start so round zero is
        // bound synchronously by HostOutput::beginSession, before the first
        // LogicalScan can enter a save worker.
        m_paimage->output().setMeasurementSessionBinder(
            [this](std::uint64_t measurementSession) {
                const auto binding = bindAutoSaveMeasurementSession(
                    measurementSession,
                    QStringLiteral("source_measurement_session_start"));
                return binding.failed ?
                    paimage::AutoSaveRoundCoordinator::kFailedGeneration :
                    binding.newSessionGen;
            });
        m_paimage->output().setSaveBoundaryFaultProbe([this] { return autoSaveFaulted(); });
        using SaveTail = paimage::HostOutput::SaveTailOutcome;
        m_paimage->output().setSaveTailSink([this](paimage::RoundIdentity round, std::uint16_t trigger,
                                                  int card, SaveTail outcome) {
            const char* reason = "rejected";
            switch (outcome) {
            case SaveTail::Admitted: reason = "admitted"; break;
            case SaveTail::SourceIncomplete: reason = "source_incomplete"; break;
            case SaveTail::SourceMissing: reason = "source_missing"; break;
            case SaveTail::UnverifiedRound: reason = "unverified_round"; break;
            case SaveTail::Expired: reason = "expired"; break;
            case SaveTail::SessionEnded: reason = "session_ended"; break;
            case SaveTail::BindingUnavailable: reason = "binding_unavailable"; break;
            case SaveTail::WriterFault: reason = "writer_fault"; break;
            case SaveTail::QueueFull: reason = "queue_full"; break;
            case SaveTail::Rejected: break;
            }
            const bool admitted = outcome == SaveTail::Admitted || outcome == SaveTail::SourceIncomplete;
            recordDiagnosticEvent("paimage.save", "failed_boundary_tail",
                outcome == SaveTail::Admitted ? DiagnosticRecorder::Severity::Info : DiagnosticRecorder::Severity::Warning,
                {{"traceSession", QString::number(round.measurementSession)},
                 {"roundGeneration", QString::number(round.roundGeneration)}, {"trigger", trigger},
                 {"card", card}, {"admitted", admitted}, {"outcome", QString::fromLatin1(reason)}});
        });
        // Reinstall on every backend generation, including a sample-depth change.
        m_paimage->output().setRingImagingTriggerLimit(m_ringImagingTriggerLimit);
        m_paimage->output().setImageEdgeSink(m_imageEdgeSink);
        m_paimage->output().scanImaging=scanImaging;
        m_paimage->output().setSaveSessionResolver(
            [this](std::uint64_t measurementSession, std::uint64_t roundGeneration) {
                return resolveAutoSaveRound(measurementSession, roundGeneration);
            });
        // Frontend Preprocessing Stage 的 session / timeout stale barrier 直接
        // 复用 measurement session 与 PhysicalRoundNormalizer 的 boundary 事实，
        // 不另造独立轮次推断。CountBoundary 不推进 barrier（见 HostOutput）。
        m_paimage->output().setFrontendSessionSink(
            [this](std::uint64_t measurementSession) {
                if (measurementSession == 0) {
                    invalidateFrontendStages();
                    return;
                }
                for (auto& stage : m_frontendStages) stage->beginSession(measurementSession);
            });
        m_paimage->output().setFrontendBarrierSink(
            [this](std::uint64_t measurementSession, std::uint64_t roundGeneration) {
                for (auto& stage : m_frontendStages)
                    stage->advanceRoundBarrier(measurementSession, roundGeneration);
            });
        m_paimageRunId=id;
        const int expected=m_config.packetsPerTrig();
        m_paimage->receiver().ingressSink=[this](int card,const paimage::TraceRecord& r){
            if(card>=0&&card<int(m_processors.size())){auto& stats=m_processors[card]->stats();
                ++stats.packetsReceived;++stats.socketPacketsReceived;stats.socketBytesReceived.fetch_add(r.length);
                if(r.length>=4)stats.observeRawReceive(r.trigger,r.packet);
            }
        };
        m_paimage->receiver().observationSink=[this,expected](const paimage::Observation& o){
            if(o.card<0||o.card>=int(m_processors.size()))return;
            auto& stats=m_processors[o.card]->stats();
            if(o.decision==paimage::Decision::Disabled)++stats.sessionBoundaryPacketsDiscarded;
            if(o.decision==paimage::Decision::Duplicate)++stats.assemblyDuplicatePackets;
            if(o.decision==paimage::Decision::OffsetOutside)++stats.assemblyOffsetOutOfRangePackets;
            if(o.decision==paimage::Decision::RecentTrigger)++stats.staleTriggerPacketsDiscarded;
            // Full triggers missing between accepted triggers: SourceCore owns
            // the per-card forward-gap fact at production ingress; count is
            // the number of completely missing triggers (T100->T104 = 3).
            if(o.decision==paimage::Decision::TriggerGap){
                stats.missingTriggerCount.fetch_add(o.count,std::memory_order_relaxed);
                stats.packetsDropped.fetch_add(static_cast<uint64_t>(o.count)*static_cast<uint64_t>(expected),std::memory_order_relaxed);
            }
            if(o.decision==paimage::Decision::Complete)++stats.triggersComplete;
            else if(o.decision==paimage::Decision::TriggerSwitch||o.decision==paimage::Decision::Timeout){
                ++stats.triggersPartial;stats.packetsDropped.fetch_add(expected>int(o.count)?expected-o.count:0);
            }
        };
        const auto generation=++m_paimageGeneration;
        m_paimage->output().setSegmentBinder([this](uint64_t session,uint64_t generation){
            if(autoSaveEnabled()) commitAutoSaveBoundary(session,generation,
                paimage::AutoSaveBoundaryKind::SegmentStart,QStringLiteral("verified_run_start"));
        });
        m_paimage->output().setSequenceSkewSink([this,generation](const auto& status) {
            auto fields=syncFields(status);
            fields.insert("action","fail_closed_sync_disabled");
            fields.insert("savingActive",status.savingActive);
            fields.insert("writerFault",status.writerFault);
            recordDiagnosticEvent("paimage.sync","cross_card_trigger_seq_skew_detected",
                                  DiagnosticRecorder::Severity::Error,fields);
            QMetaObject::invokeMethod(this,[this,generation,status] {
                if (m_running && m_paimage && m_paimageGeneration==generation &&
                    m_measurementRunning && m_measurementSessionToken==status.measurementSession)
                    emit sequenceSkewDetected(status);
            },Qt::QueuedConnection);
        });
        m_paimage->feedbackSink=[this,generation](int card,int type,qint64 receivedNs){
            QMetaObject::invokeMethod(this,[this,generation,card,type,receivedNs]{
                if(!m_running||!m_paimage||m_paimageGeneration!=generation)return;
                const auto dispatchBegin=paimage::SocketReceiver::now();
                m_paimage->feedback(card,type);
                const auto dispatchEnd=paimage::SocketReceiver::now();
                if(type==1){m_cardsReady.at(card)=true;emit cardReady(card);if(isAllCardsReady())emit allCardsReady();}
                if(type==2)emit configAcked(card);
                recordDiagnosticEvent("paimage.control","feedback_dispatched",
                    DiagnosticRecorder::Severity::Info,
                    {{"card",card},{"feedbackType",type},{"receiveMonotonicNs",QString::number(receivedNs)},
                     {"dispatchStartNs",QString::number(dispatchBegin)},
                     {"dispatchEndNs",QString::number(dispatchEnd)},
                     {"uiCallbackSpanNs",QString::number(dispatchEnd-dispatchBegin)},
                     {"uiDispatchLatencyNs",QString::number(dispatchBegin>=receivedNs?dispatchBegin-receivedNs:0)}});
                pollPaimage();
            },Qt::QueuedConnection);
        };
        std::string message;if(!m_paimage->listen(message)){error=QString::fromStdString(message);m_paimage.reset();return false;}
        recordDiagnosticEvent("paimage.socket","timestamp_capability",DiagnosticRecorder::Severity::Info,
            {{"requestedMode",paimage::socketTimestampModeName(timestampMode)},
             {"enabled",m_paimage->receiver().socketTimestampEnabled()},
             {"status",QString::fromStdString(m_paimage->receiver().socketTimestampStatus())},
             {"wsaRecvMsgAvailable",m_paimage->receiver().socketTimestampFunctionAvailable()}});
        recordDiagnosticEvent("paimage.lifecycle","source_listener_created",DiagnosticRecorder::Severity::Info,
            {{"traceDirectory",tracePath},{"runId",id},{"samples",m_config.samplesPerTrig()}});
        scheduleNetworkSnapshot("paimage_listener_created","listening",m_currentConfigId);
        return true;
    }catch(const std::exception& e){error=QString::fromUtf8(e.what());m_paimage.reset();return false;}
}

bool NetworkController::startPaimage(const AcqConfig& config,std::function<void()> onStarted,std::function<void()> onFailed){
    if(config.nCards<1||config.nCards>32||config.samplesPerTrig()<128||
       (config.bitsPerChannel!=16&&config.bitsPerChannel!=32)||config.logicalTriggersPerRound<=0){
        emit errorOccurred(QStringLiteral("PAimage采集配置无效：检查卡数、位宽及采样点数"));if(onFailed)onFailed();return false;}
    if (m_paimageStopPending || m_running || m_stopThread.joinable()){emit errorOccurred(QStringLiteral("请等待当前监听停止后再启动"));if(onFailed)onFailed();return false;}
    m_config=config;m_targetIPs.clear();
    constexpr qint64 detailDurationNs = 15LL * 60 * 1000000000;
    m_paimageDiagnosticDeadlineNs = (config.diagnosticTraceEnabled || config.diagnosticLevel>=1)
        ? paimage::SocketReceiver::now()+detailDurationNs : 0;
    m_paimageDiagnosticPaused=false;
    m_paimageLastBytes.assign(config.nCards,0);
    for(int c=0;c<config.nCards;++c)m_targetIPs.push_back(config.targetIPs.empty()?QString("192.168.0.%1").arg(c+2):
        (c<int(config.targetIPs.size())?QString::fromStdString(config.targetIPs[c]):QString()));
    if(m_config.localBindIP.empty()&&!m_targetIPs.empty()){
        // Host interface selection only: read Windows route, then explicitly
        // bind the recovered control socket. No interface/ARP/driver mutation.
        SOCKADDR_INET destination{},source{};destination.si_family=AF_INET;
        InetPtonA(AF_INET,m_targetIPs.front().toStdString().c_str(),&destination.Ipv4.sin_addr);
        MIB_IPFORWARD_ROW2 route{};
        if(GetBestRoute2(nullptr,0,nullptr,&destination,0,&route,&source)==NO_ERROR){
            char text[INET_ADDRSTRLEN]{};InetNtopA(AF_INET,&source.Ipv4.sin_addr,text,sizeof(text));m_config.localBindIP=text;
        }
    }
    m_cardsReady.assign(config.nCards,false);m_cardDiagnostics.assign(config.nCards,CardDiagnosticState{});
    m_lastPktsReceived.assign(config.nCards,0);m_lastPktsDropped.assign(config.nCards,0);m_lastTrigsComplete.assign(config.nCards,0);
    m_measurementSessionToken=0;m_measurementRunning=false;m_paimageStartPending=false;
    m_activeAcquisitionSource.reset();
    m_measurementState=MeasurementState::Disarmed;m_configPhase=ConfigPhase::Idle;
    m_processors.clear();m_savers.clear();m_displayBuffers.clear();m_frontendStages.clear();
    m_publisher=std::make_unique<FramePublisher>(this);m_publisher->configure(config.enablePublisher,config.nCards,config.samplesPerTrig());
    if(config.enablePublisher)m_publisher->start();
    for(int c=0;c<config.nCards;++c){
        auto display=std::make_unique<DisplayBuffer>();auto saver=std::make_unique<FileSaver>(c);
        // Offline FBP calibration is paused. Keep raw file identity and
        // historical sidecar name reservations active.
        saver->setRawAcquisitionEvidence(config.bitsPerChannel, config.sampleIntervalNs, /*writeSidecar=*/false);
        // Frontend Preprocessing Stage：每卡一个异步 worker。stage 必须在任何
        // 可能提交 frontend frame 的路径之前启动（Task 3.7）。
        auto frontend=std::make_unique<FrontendPreprocessor>(c);
        DisplayBuffer* displayPtr=display.get();
        frontend->setDisplayBuffer(displayPtr);
        frontend->setRingSink(m_ringFeedSink);
        // Frontend 滤波配置在监听启动前已可下发；新建 stage 同步继承该配置副本，
        // 使启动时即与 UI/持久化一致。
        if (m_frontendFilterBank)
            frontend->installFilterBank(m_frontendFilterConfig, m_frontendFilterBank, m_frontendImagingRevision);
        else
            frontend->setFilterConfig(m_frontendFilterConfig);
        frontend->start();
        // DataProcessor 热路径只做 frontend enqueue；deep copy / display
        // preparation / Ring 分发全部在 stage worker 内完成。
        auto processor=std::make_unique<DataProcessor>(c,nullptr,config.enablePublisher?m_publisher.get():nullptr,config,
            [stage=frontend.get()](const TriggerGroupPtr& group){return stage->submit(group);});
        processor->setSessionGenReader([this]{return autoSessionGen();});
        connect(saver.get(),&FileSaver::errorOccurred,this,&NetworkController::errorOccurred);
        connect(saver.get(),&FileSaver::statusMessage,this,&NetworkController::statusMessage);
        connect(saver.get(),&FileSaver::fileRolled,this,&NetworkController::fileSaverRollover);
        m_frontendStages.push_back(std::move(frontend));
        m_displayBuffers.push_back(std::move(display));m_savers.push_back(std::move(saver));m_processors.push_back(std::move(processor));
    }
    QString error;if(!createPaimageBackend(error)){
        if(m_publisher){m_publisher->requestInterruption();m_publisher->wait();m_publisher.reset();}
        // 上游提交失败回滚：先停止/清空 stage，再销毁 DisplayBuffer 依赖。
        stopFrontendStages();
        if(m_paimageTrace)m_paimageTrace->stop();
        if(m_paimageTiming)m_paimageTiming->stop();
        if(m_paimageLoopLog)m_paimageLoopLog->stop();
        m_paimage.reset();m_paimageTrace.reset();m_paimageTiming.reset();m_paimageLoopLog.reset();m_paimageTraceLease.reset();m_paimageDetailLease.reset();m_paimageTracePath.clear();
        m_processors.clear();m_savers.clear();m_displayBuffers.clear();
        emit errorOccurred("PAimage-derived 监听失败："+error);if(onFailed)onFailed();return false;
    }
    m_running=true;m_lastStatsMs=QDateTime::currentMSecsSinceEpoch();m_lastRuntimeSnapshotMs=0;m_lastIngressSnapshotMs=0;
    m_paimageTimer=new QTimer(this);connect(m_paimageTimer,&QTimer::timeout,this,&NetworkController::pollPaimage);m_paimageTimer->start(20);
    m_paimageLoopMonitorTimer=new QTimer(this);connect(m_paimageLoopMonitorTimer,&QTimer::timeout,this,&NetworkController::pollPaimageLoopMonitor);m_paimageLoopMonitorTimer->start(100);
    m_paimageLastBurstEpoch=0;m_paimageLastStallWarnMs=0;
    m_statsTimer=new QTimer(this);connect(m_statsTimer,&QTimer::timeout,this,&NetworkController::onStatsTimer);m_statsTimer->start(STATS_UPDATE_MS);
    recordDiagnosticEvent("paimage.lifecycle","listener_started",DiagnosticRecorder::Severity::Info,
        {{"backendId","paimage-derived"},{"localBindIP",QString::fromStdString(m_config.localBindIP)},
         {"startupPolicy",m_config.startupIdleMs>0?"legacy":"bypass"},
         {"startupIdleMsRequested",m_config.startupIdleMs>0?1000:0},
         {"startupIdleMsEffective",m_config.startupIdleMs},
         {"startupTrialId",QString::fromStdString(startupTrialId())}});
    emit statusMessage(QStringLiteral("PAimage-derived：单接收线程及两个源输出线程已启动"), /*diagnosticOnly=*/true);if(onStarted)onStarted();return true;
}

std::optional<paimage::CardSequenceSkewSnapshot> NetworkController::sequenceSkewSnapshot() const {
    if (!m_paimage) return {};
    return m_paimage->output().sequenceSkewSnapshot();
}
void NetworkController::recordPaimageSnapshot(){
    if(!m_paimage)return;
    const auto counters=m_paimage->receiver().counters();QJsonArray buffers,bytes;
    const auto outputStats=m_paimage->output().stats();
    const auto roundStats=m_paimage->output().normalizerSnapshot();
    for(auto n:m_paimage->receiver().receiveBuffers())buffers.append(n<0?QJsonValue("unknown"):QJsonValue(n));
    for(const auto& p:m_processors)bytes.append(QString::number(p->stats().socketBytesReceived.load()));
    QJsonObject fields{{"backendId","paimage-derived"},{"configId",m_currentConfigId},
        {"measurementSessionId",m_measurementSessionId},{"traceSession",QString::number(m_measurementSessionToken)},
        {"recvfromDatagrams",QString::number(m_paimage->receiver().ingress())},{"perCardDataBytes",bytes},
        {"sourceCompleteCards",QString::number(counters.completeCards)},
        {"sourceStartupFilteredCards",QString::number(counters.startupFilteredCards)},
        {"sourceStartupFilteredSync",QString::number(counters.startupFilteredSync)},
        {"sourceStartupIncompleteCounter",QString::number(counters.startupIncomplete)},
         {"sourceRuntimeIncompleteCounter",QString::number(counters.runtimeIncomplete)},
         {"incompleteCounterUnit","source mixed card/sync events; inspect per-object trace"},
         {"roundGeneration",QString::number(roundStats.roundGeneration)},
         {"configuredLogicalTriggersPerRound",QString::number(roundStats.configuredLogicalTriggersPerRound)},
         {"physicalDistinctObserved",QString::number(roundStats.physicalDistinctObserved)},
         {"operationalControlFiltered",QString::number(roundStats.operationalControlFiltered)},
         {"logicalDistinctAccepted",QString::number(roundStats.logicalDistinctAccepted)},
         {"countBoundaryResets",QString::number(roundStats.countBoundaryResets)},
         {"timeoutBoundaryResets",QString::number(roundStats.timeoutBoundaryResets)},
         {"currentLogicalDistinctCount",QString::number(roundStats.currentLogicalDistinctCount)},
         {"startupFilterTriggerCount",QString::number(roundStats.startupFilterTriggerCount)},
         {"disableCountBoundary",roundStats.disableCountBoundary},
         {"currentPhysicalDistinctCount",QString::number(roundStats.currentPhysicalDistinctCount)},
         {"currentStartupFilteredCount",QString::number(roundStats.currentStartupFilteredCount)},
         {"lastCompletedPhysicalDistinctCount",QString::number(roundStats.lastCompletedPhysicalDistinctCount)},
         {"lastCompletedStartupFilteredCount",QString::number(roundStats.lastCompletedStartupFilteredCount)},
         {"physicalRoundTimeoutResetSec",roundStats.timeoutResetSec},
         {"physicalRoundTimeoutEnabled",roundStats.timeoutResetNs>0},
         {"physicalRoundTimeoutSource","AcquisitionRoundPlan.timeoutSec"},
         {"assemblyTimeoutIsNotRoundBoundary",true},
         {"lastDistinctTriggerTimeNs",QString::number(roundStats.lastDistinctTriggerTimeNs)},
         {"lastDistinctTriggerSeq",roundStats.hasLastDistinctTrigger
              ? QJsonValue(static_cast<int>(roundStats.lastDistinctTriggerSeq)) : QJsonValue()},
         {"roundState",QString::fromLatin1(paimage::physicalRoundStateName(roundStats.state))},
         {"firstVisibleFilterMode",roundStats.firstVisibleFilterMode},
         {"recentDecisionCacheSize",static_cast<qint64>(roundStats.recentDecisionCacheSize)},
         {"recentDecisionCacheCapacity",static_cast<qint64>(roundStats.recentDecisionCacheCapacity)},
         {"dataReceiveBuffers",buffers},{"feedbackReceiveBuffer",m_paimage->receiver().feedbackReceiveBuffer()},
        {"receivePriorityRequested",2},{"receivePriorityError",m_paimage->receiver().priorityResult()},
        {"receivePriorityActual",m_paimage->receiver().actualPriority()},
        {"receiveHardErrors",QString::number(m_paimage->receiver().hardErrors())},
        {"lastSocketError",m_paimage->receiver().lastSocketError()},
        {"socketTimestampMode",paimage::socketTimestampModeName(m_paimage->receiver().socketTimestampMode())},
        {"socketTimestampStatus",QString::fromStdString(m_paimage->receiver().socketTimestampStatus())},
        {"socketTimestampedPackets",QString::number(m_paimage->receiver().socketTimestampedPackets())},
        {"socketTimestampControlTruncated",QString::number(m_paimage->receiver().socketTimestampControlTruncated())},
        {"affinityQuery","unknown; no affinity request"},{"driverVersion","unknown"},
        {"sourceSyncBlockSize",50},
        {"savingRequested",m_paimageSavingRequested},{"legacyProcessorCountersNotApplicable",true},
        {"saveQueueEnqueued",QString::number(outputStats.saveEnqueued)},
        {"saveQueueDequeued",QString::number(outputStats.saveDequeued)},
        {"saveQueueCurrentDepth",QString::number(outputStats.saveCurrentDepth)},
        {"saveQueuePeakDepth",QString::number(outputStats.savePeakDepth)},
        {"saveQueueFull",QString::number(outputStats.saveQueueFull)},
        {"saveWorkerMaxNs",QString::number(outputStats.maxSaveWorkerNs)},
        {"traceIncomplete",m_paimageTrace&&m_paimageTrace->incomplete()}};
    const auto sync=syncFields(m_paimage->output().sequenceSkewSnapshot());
    for (auto it=sync.begin();it!=sync.end();++it) fields.insert(it.key(),it.value());
    recordDiagnosticEvent("paimage.snapshot","source_snapshot",DiagnosticRecorder::Severity::Info,fields);
}

void NetworkController::pollPaimageLoopMonitor(){
    if(!m_running||!m_paimage||m_paimageConfigDrain)return;
    const auto nowNs=paimage::SocketReceiver::now();
    if(m_paimageSaveGeneration&&!m_paimageSaveAppliedLogged&&
       m_paimage->output().savingApplied(m_paimageSaveGeneration)){
        m_paimageSaveAppliedLogged=true;
        recordDiagnosticEvent("paimage.save","save_configuration_applied",DiagnosticRecorder::Severity::Info,
            {{"generation",QString::number(m_paimageSaveGeneration)},
             {"appliedMonotonicNs",QString::number(nowNs)},
             {"directory",m_paimageSaveDir}});
    }
    if(m_paimageDiagnosticPaused)return;
    if(m_paimageDiagnosticDeadlineNs>0 && nowNs>=m_paimageDiagnosticDeadlineNs){
        if(m_paimageTrace)m_paimageTrace->pause();
        if(m_paimageTiming)m_paimageTiming->pause();
        if(m_paimageLoopLog)m_paimageLoopLog->pause();
        m_paimageDiagnosticPaused=true;
        recordDiagnosticEvent("paimage.lifecycle","detailed_diagnostics_window_ended",DiagnosticRecorder::Severity::Info,
            {{"deadlineNs",QString::number(m_paimageDiagnosticDeadlineNs)},{"runId",m_paimageRunId}});
        emit statusMessage(QStringLiteral("详细诊断已结束，继续记录日常日志"));
        return;
    }
    if(!m_paimageLoopLog)return;
    const auto progress=m_paimageLoopLog->lastProgressNs();
    // 100 ms sampling cannot observe every 20 ms stall and this hint alone
    // never proves CPU preemption; WPR scheduling evidence must match.
    if(m_paimage->receiver().isRunning()&&progress&&nowNs-progress>20*1000000){
        paimage::LoopRecord stalled;stalled.timeNs=nowNs;stalled.spanNs=nowNs-progress;
        stalled.kind=std::uint16_t(paimage::LoopKind::Stalled);stalled.threadId=quint32(quintptr(QThread::currentThreadId()));
        stalled.payloadA=progress;m_paimageLoopLog->push(stalled);
        const auto nowMs=QDateTime::currentMSecsSinceEpoch();
        if(nowMs-m_paimageLastStallWarnMs>=5000){m_paimageLastStallWarnMs=nowMs;
            recordDiagnosticEvent("paimage.loop","loop_stall_hint",DiagnosticRecorder::Severity::Warning,
                {{"progressMonotonicNs",QString::number(progress)},
                 {"stalledNs",QString::number(nowNs-progress)},
                 {"samplingIntervalMs",100},
                 {"note","100ms sampler cannot observe every 20ms stall and does not prove CPU preemption"}});}
    }
    const auto epoch=m_paimageLoopLog->freezeEpoch();
    if(epoch!=m_paimageLastBurstEpoch){
        m_paimageLastBurstEpoch=epoch;
        recordDiagnosticEvent("paimage.loop","receive_burst_detected",DiagnosticRecorder::Severity::Info,
            {{"freezeEpoch",QString::number(epoch)},{"trialId",QString::fromStdString(startupTrialId())},
             {"runId",m_paimageRunId},{"detectMonotonicNs",QString::number(nowNs)},
             {"note","burst marker only; session handling, assembly cleanup and round attribution are unchanged"}});
    }

}

void NetworkController::requestPaimageStop() {
    m_running = false;
    m_paimageStopPending = true;
    m_paimageStartPending = false;
    {
        const std::lock_guard<std::mutex> lock(m_rawSaveIntentMutex);
        m_rawSaveIntent = {};
    }
    for (QTimer** timer : {&m_paimageTimer, &m_paimageLoopMonitorTimer, &m_statsTimer}) {
        if (*timer) {
            (*timer)->stop();
            (*timer)->deleteLater();
            *timer = nullptr;
        }
    }
    if (m_paimage && !m_paimageConfigDrain) m_paimage->requestStop();
    if (m_publisher) m_publisher->requestInterruption();
}

void NetworkController::waitForPaimageWorkers() {
    // HostOutput and the receiver can both touch the frontend stages.
    if (m_paimage) m_paimage->stop();
    if (m_publisher) m_publisher->wait();
    if (m_paimageTrace) m_paimageTrace->stop();
    if (m_paimageTiming) m_paimageTiming->stop();
    if (m_paimageLoopLog) m_paimageLoopLog->stop();
}

void NetworkController::finishPaimageStop() {
    // Only the controller's Qt thread finalizes: via the queued callback on
    // normal stop, or directly in the destructor if that event cannot run.
    if (m_stopThread.joinable()) {
        m_stopThread.join();
    } else {
        requestPaimageStop();
        waitForPaimageWorkers();
    }
    finishPaimageSaveReceipt(m_suspendedSaveReceipt, QStringLiteral("listener_stopped_during_configuration"));
    finishPaimageSaveReceipt(m_paimageSaveReceipt, QStringLiteral("listener_stopped"));
    m_suspendedSaveReceipt.reset();
    m_paimageSaveReceipt.reset();
    m_paimage.reset();
    m_paimageTrace.reset();
    m_paimageTiming.reset();
    m_paimageLoopLog.reset();
    m_paimageTraceLease.reset();
    m_paimageDetailLease.reset();
    m_processors.clear();
    stopFrontendStages();
    m_savers.clear();
    m_displayBuffers.clear();
    m_publisher.reset();
    m_measurementRunning = false;
    m_activeAcquisitionSource.reset();
    m_paimageSavingRequested = false;
    m_paimageConfigDrain = false;
    m_paimageStopPending = false;
}

void NetworkController::stopPaimage() {
    if (!m_running) return;
    recordPaimageSnapshot();
    requestPaimageStop();
    if (m_paimageConfigDrain) return; // The existing drain completion finalizes stop.
    m_stopThread = std::thread([this] {
        waitForPaimageWorkers();
        QMetaObject::invokeMethod(this, [this] {
            finishPaimageStop();
            diagnostic_storage::pruneTraces(QDir(QCoreApplication::applicationDirPath()).filePath("paimage-traces"));
            emit stopped();
        }, Qt::QueuedConnection);
    });
}

void NetworkController::recordPaimageSaveResult(const std::shared_ptr<SaveReceipt>& receipt,
                                                FileSaver::SaveResult result, const QString& reason)
{
    if (!receipt) return;
    {
        const std::lock_guard<std::mutex> lock(receipt->mutex);
        auto& card = receipt->cards.at(result.cardId);
        if (card.finished) return;
        auto& totals = card.totals;
        totals.cardId = result.cardId;
        totals.confirmed += result.confirmed;
        totals.discarded += result.discarded;
        totals.failed += result.failed;
        totals.admitted += result.admitted;
        totals.rejected += result.rejected;
        totals.ioFault = totals.ioFault || result.ioFault;
        if (!result.configurationSegment) {
            card.finished = true;
            result = totals;
        }
    }
    // A rejection may be an intentional late-tail exclusion. Surface the
    // counters for review without claiming that each rejection is data loss.
    const bool review = result.rejected || result.discarded || result.failed ||
        result.admitted != result.confirmed + result.discarded + result.failed;
    recordDiagnosticEvent("paimage.save", result.configurationSegment
            ? "save_request_segment_settled" : "save_request_settled",
        result.ioFault ? DiagnosticRecorder::Severity::Error :
            (review ? DiagnosticRecorder::Severity::Warning : DiagnosticRecorder::Severity::Info),
        {{"requestId", QString::number(receipt->requestId)}, {"card", result.cardId},
         {"admitted", QString::number(result.admitted)}, {"rejected", QString::number(result.rejected)},
         {"confirmed", QString::number(result.confirmed)}, {"discarded", QString::number(result.discarded)},
         {"failed", QString::number(result.failed)}, {"ioFault", result.ioFault}, {"reason", reason}});
}

void NetworkController::finishPaimageSaveReceipt(const std::shared_ptr<SaveReceipt>& receipt, const QString& reason)
{
    if (!receipt) return;
    for (std::size_t card = 0; card < receipt->cards.size(); ++card) {
        FileSaver::SaveResult result{};
        result.cardId = int(card);
        recordPaimageSaveResult(receipt, result, reason);
    }
}

void NetworkController::applyPaimageSaveRequest(bool resume)
{
    const auto request = m_saveRequestId;
    const auto resultSink = [this, receipt = m_paimageSaveReceipt](const FileSaver::SaveResult& result) {
        recordPaimageSaveResult(receipt, result,
            result.configurationSegment ? QStringLiteral("configuration_drain") : QStringLiteral("writer_settled"));
    };
    const auto healthSink = [this, request](int healthy, int total) {
        QMetaObject::invokeMethod(this, [this, request, healthy, total] {
            if (!m_running || !m_paimageSavingRequested || request != m_saveRequestId) return;
            recordDiagnosticEvent("paimage.save", "save_writer_health",
                healthy == total ? DiagnosticRecorder::Severity::Info : DiagnosticRecorder::Severity::Warning,
                {{"requestId", QString::number(request)}, {"healthyCards", healthy}, {"cards", total}});
            if (healthy == 0) stopSaving();
            emit rawSaveHealthChanged(healthy, total);
        }, Qt::QueuedConnection);
    };
    const auto intent=rawSaveIntent();
    const auto activate=[this,intent](const paimage::PhysicalRoundNormalizer::Snapshot& s) {
        if (!intent.automatic) return true;
        if (intent.autoSaveRequestId!=autoSaveRequestId() || !m_autoSaveCoordinator.enabled()) return false;
        if (s.measurementSession) {
            const auto bound=bindAutoSaveMeasurementRound(s.measurementSession,s.roundGeneration,
                QStringLiteral("source_atomic_auto_enable"));
            if (!bound.committed || bound.requestId!=intent.autoSaveRequestId) return false;
        }
        m_autoSaveActive=intent.autoSaveRequestId;
        return true;
    };
    const auto audit=[this,request](const paimage::RawSaveReceipt& r) {
        const auto& t=r.totals;
        const QString phase=QString::fromLatin1(r.event);
        const QString capture=r.capture ? QString::fromStdString(*r.capture) : QString{};
        const bool round=phase=="round" || phase=="fragment";
        const bool end=phase=="measurement" || phase=="request" || phase=="listener" ||
                       phase=="reconfigure" || phase=="superseded";
        const bool alarm=!round && !end && phase!="partial_start";
        const auto identity=QStringLiteral("原始保存 #%1 / 会话 %2 / 卡 %3")
            .arg(request).arg(r.round.measurementSession).arg(r.card+1);
        if (alarm || phase=="partial_start") {
            // Queued only: this may run under the receiver's core lock.
            const auto message=identity+QStringLiteral(" / 轮 %1：").arg(r.round.roundGeneration)+
                (alarm ? QStringLiteral("数据不完整，已记录缺口：%1").arg(phase) :
                         QStringLiteral("中途开启，本轮仅部分保存"));
            QMetaObject::invokeMethod(this,[this,message]{ emit statusMessage(message); },Qt::QueuedConnection);
        }
        recordDiagnosticEvent("paimage.save","raw_save_audit",
            (t.gap() || alarm) ? DiagnosticRecorder::Severity::Warning : DiagnosticRecorder::Severity::Info,
            {{"requestId",QString::number(request)},{"captureId",capture},{"phase",phase},
             {"traceSession",QString::number(r.round.measurementSession)},{"card",r.card},
             {"round",QString::number(r.round.roundGeneration)},{"expected",QString::number(t.expected)},
             {"controls",QString::number(t.controls)},{"excluded",QString::number(t.excluded)},
             {"admitted",QString::number(t.admitted)},{"pairedConfirmed",QString::number(t.confirmed)},
             {"sourceIncomplete",QString::number(t.incomplete)},{"sourceGap",QString::number(t.sourceGap)},
             {"truncated",QString::number(t.truncated)},{"interrupted",QString::number(t.interrupted)},
             {"queueFull",QString::number(t.queueFull)},{"missingBinding",QString::number(t.binding)},
             {"writerRejected",QString::number(t.writerRejected)},{"otherRejected",QString::number(t.otherRejected)},
             {"consumerFailed",QString::number(t.consumerFailed)},{"admittedDiscard",QString::number(t.discarded)},
             {"unresolved",QString::number(t.unresolved)},{"positionGaps",QString::number(t.positionGaps)},
             {"fragments",QString::number(t.fragments)},{"fragmentA",QString::fromStdString(r.firstFragment)},
             {"partial",t.partial},{"variable",t.variable},{"orderUnknown",t.orderUnknown},
             {"ioFault",t.ioFault},{"softwareCovered",t.covered()}});
        if (end || t.fragments) {
            const auto status=t.ioFault ? QStringLiteral("写入失败或未确认") :
                t.gap() ? QStringLiteral("不完整") : t.fragments ? QStringLiteral("存在隔离分片，需核对") :
                t.covered() ? QStringLiteral("A/B 软件范围已核对，物理相位未验证") :
                t.admitted ? QStringLiteral("部分或非固定轮，完整性未确认") : QStringLiteral("无已接纳数据");
            emit statusMessage(identity+QStringLiteral("（%1）：%2；接纳 %3，双路确认 %4，队列满 %5，分片 %6")
                .arg(phase,status).arg(t.admitted).arg(t.confirmed).arg(t.queueFull).arg(t.fragments));
        }
    };
    paimage::scan::Request report;
    report.request=request;
    report.dir=m_paimageSaveDir;
    report.suffix=m_paimageSaveSuffix;
    report.count=m_paimageSaveCount;
    if (intent.automatic) {
        report.automatic=intent.autoSaveRequestId;
        report.resolve=m_autoSaveCoordinator.scanResolver();
    }
    m_paimageSaveGeneration = resume ? m_paimage->output().resumeSaving(resultSink, healthSink, audit, report)
        : m_paimage->output().startSaving(m_paimageSaveDir, m_paimageSaveCount, m_paimageSaveSuffix,
              m_autoSaveCoordinator.directoryResolver(), resultSink, healthSink, audit, activate, report);
    m_paimageSaveAppliedLogged = false;
}

bool NetworkController::configurePaimage(int ns, int a, int b, const QString& trigger)
{
    if (!m_running || !m_paimage || m_measurementRunning ||
        m_paimageStartPending || m_paimageConfigDrain) return false;
    m_currentConfigId = QString("config-%1").arg(m_nextConfigId++);
    if (ns == m_config.acqTimeNs) return dispatchPaimageConfig(ns, a, b, trigger);

    m_suspendedSaveReceipt = m_paimageSavingRequested ? m_paimageSaveReceipt : nullptr;
    if (m_suspendedSaveReceipt) m_paimage->output().prepareConfigurationRestart();
    m_paimageConfigDrain = true;
    m_configPhase = ConfigPhase::WaitingAck;
    emit configurationDrainChanged(true);
    m_stopThread = std::thread([this, ns, a, b, trigger] {
        m_paimage->stop();
        if (m_paimageTrace) m_paimageTrace->stop();
        if (m_paimageTiming) m_paimageTiming->stop();
        if (m_paimageLoopLog) m_paimageLoopLog->stop();

        QMetaObject::invokeMethod(this, [this, ns, a, b, trigger] {
            m_stopThread.join();
            m_paimageConfigDrain = false;
            emit configurationDrainChanged(false);
            if (!m_running) {
                finishPaimageStop();
                diagnostic_storage::pruneTraces(QDir(QCoreApplication::applicationDirPath()).filePath("paimage-traces"));
                emit stopped();
                return;
            }
            m_paimage.reset();
            m_paimageTrace.reset();
            m_paimageTiming.reset();
            m_paimageLoopLog.reset();
            m_paimageTraceLease.reset();
            m_config.acqTimeNs = ns;

            const bool resume = m_paimageSavingRequested && m_paimageSaveReceipt == m_suspendedSaveReceipt;
            if (!resume)
                finishPaimageSaveReceipt(m_suspendedSaveReceipt, QStringLiteral("stopped_during_configuration"));
            m_suspendedSaveReceipt.reset();
            QString error;
            if (!createPaimageBackend(error)) {
                finishPaimageSaveReceipt(m_paimageSaveReceipt, QStringLiteral("configuration_failed"));
                m_configPhase = ConfigPhase::Failed;
                if (m_paimageStartPending)
                    emit measurementStartFailed(m_pendingMeasurementSessionId, error);
                emit errorOccurred(error);
                stopPaimage();
                return;
            }
            if (m_paimageSavingRequested) applyPaimageSaveRequest(resume);
            recordDiagnosticEvent("paimage.lifecycle", "configuration_listener_restart",
                DiagnosticRecorder::Severity::Info, {{"samples", m_config.samplesPerTrig()}});
            dispatchPaimageConfig(ns, a, b, trigger);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool NetworkController::dispatchPaimageConfig(int ns, int a, int b, const QString& trigger)
{
    m_config.delayA=a;m_config.delayB=b;
    recordDiagnosticEvent("paimage.config","configuration_requested",DiagnosticRecorder::Severity::Info,
        {{"configId",m_currentConfigId},{"acqTimeNs",ns},{"delayA",a},{"delayB",b},
         {"samples",m_config.samplesPerTrig()},{"bits",m_config.bitsPerChannel},{"sourceSyncBlockSize",50}});
    m_currentConfigTrigger=trigger;m_paimageConfigReported=false;m_configPhase=ConfigPhase::WaitingAck;
    const bool ok=m_paimage->configure(ns,a,b);pollPaimage();return ok;
}
void NetworkController::pollPaimage(){
    if(!m_running||!m_paimage||m_paimageConfigDrain)return;
    if(!m_paimage->receiver().isRunning()){
        emit errorOccurred(QString("PAimage接收线程已退出，socket错误码 %1").arg(m_paimage->receiver().lastSocketError()));
        stopPaimage();return;
    }
    m_paimage->poll();
    if (m_paimageTimer) {
        const auto& output=m_paimage->output();
        const bool pending=output.hasPendingSyncAdmission();
        const auto status=output.sequenceSkewSnapshot();
        const int interval=pending && (status.rechecking || status.trustedPeriodNs<10000000) ? 5 : 20;
        if (m_paimageTimer->interval()!=interval) m_paimageTimer->setInterval(interval);
    }
    if(!m_paimageConfigReported&&!m_paimage->configuring()&&m_configPhase==ConfigPhase::WaitingAck){
        m_paimageConfigReported=true;
        if(m_paimage->configured()){m_configPhase=ConfigPhase::Confirmed;emit configConfirmed();}
        else{m_configPhase=ConfigPhase::Failed;for(int c=0;c<m_config.nCards;++c)if(!m_paimage->acknowledgements()[c])emit configAckFailed(c);
            if (m_paimageStartPending) {
                m_paimageStartPending = false;
                emit measurementStartFailed(std::exchange(m_pendingMeasurementSessionId, {}), "PAimage CONFIG failed");
            }
        }
    }
    if (m_paimageStartPending && m_configPhase == ConfigPhase::Confirmed) {
        m_paimageStartPending = false;
        startPaimageMeasurement();
    }
}
bool NetworkController::startPaimageMeasurement(){
    if (!m_running || !m_paimage || m_measurementRunning || m_paimageStartPending) return false;
    if (m_paimageConfigDrain || m_paimage->configuring()) {
        m_paimageStartPending = true;
        if (m_pendingMeasurementSessionId.isEmpty())
            m_pendingMeasurementSessionId = newMeasurementSessionId();
        return true;
    }
    if (m_configPhase != ConfigPhase::Confirmed || !m_paimage->configured()) {
        m_pendingMeasurementSessionId.clear();
        return false;
    }
    const auto id = m_pendingMeasurementSessionId.isEmpty()
        ? newMeasurementSessionId() : std::exchange(m_pendingMeasurementSessionId, {});
    m_paimage->output().setScanConfig(m_config);
    m_activeAcquisitionSource = AcquisitionSourceContract{m_measurementSessionToken, m_config};
    auto& output = m_paimage->output();
    const auto plan = output.normalizerSnapshot().policy;
    emit measurementPreparing(m_measurementSessionToken);
    const bool ok = m_paimage->startMeasurement(m_measurementSessionToken);
    recordDiagnosticEvent("paimage.measure",ok?"measurement_started":"measurement_start_failed",DiagnosticRecorder::Severity::Info,
        {{"measurementSessionId",id},{"traceSession",QString::number(m_measurementSessionToken)},
         {"captureId",output.captureId()},{"configId",m_currentConfigId},{"backendId","paimage-derived"},
         {"availablePolicyRevision",QString::number(plan.revision)},
         {"plannedAlines",plan.totalAlines},
         {"plannedChannels",plan.channelCount},
         {"configuredLogicalTriggersPerRound",qint64(plan.logicalTriggers)},
         {"startupFilterTriggerCount",QString::number(plan.startupControls)},
         {"disableCountBoundary",plan.disableCount},{"timeoutSec",plan.timeoutSec},
         {"samples",m_config.samplesPerTrig()},{"bits",m_config.bitsPerChannel}});
    if (ok) {
        m_measurementSessionId = id;
        m_measurementRunning = true;
        m_measurementState = MeasurementState::Running;
        emit measurementStarted(id);
    } else {
        m_activeAcquisitionSource.reset();
        emit measurementStartFailed(id,"PAimage START failed or CONFIG unconfirmed");
    }
    return ok;
}
bool NetworkController::stopPaimageMeasurement(){
    if (!m_measurementRunning || !m_paimage || !m_activeAcquisitionSource) return false;
    if (m_paimageSavingRequested)
        emit statusMessage(QStringLiteral("会话 %1：STOP 处理中，原始保存待排水确认").arg(m_measurementSessionToken));
    const bool ok=m_paimage->stopMeasurement();
    const auto& sends = m_paimage->stopCardSends();
    QJsonArray localSends;
    int sentCount = 0;
    for (int ordinal = 0; ordinal < int(sends.size()); ++ordinal) {
        const auto& result = sends[ordinal];
        sentCount += result.sent;
        localSends.append(QJsonObject{{"cardOrdinal", ordinal},
            {"attempted", result.attempted}, {"sent", result.sent},
            {"bytes", result.bytes}, {"socketError", result.error}});
    }
    recordDiagnosticEvent("paimage.measure",ok?"measurement_stopped":"measurement_stop_failed",DiagnosticRecorder::Severity::Info,
        {{"measurementSessionId",m_measurementSessionId},
         {"traceSession",QString::number(m_measurementSessionToken)},{"configId",m_currentConfigId},
         {"commandSucceeded",ok},{"sentCards",sentCount},{"localSends",localSends},
         {"hardwareStopConfirmed",false}});
    if (ok) {
        const auto session = m_activeAcquisitionSource->measurementSession;
        m_activeAcquisitionSource.reset();
        m_measurementRunning = false;
        m_measurementState = MeasurementState::Disarmed;
        emit measurementInputFenced(session);
        emit measurementStopped(m_measurementSessionId, true);
    } else {
        emit measurementStopFailed(m_measurementSessionId, sentCount > 0
            ? QStringLiteral("部分 STOP 命令未发送，设备状态未确认，仍保留本次采集与写盘")
            : QStringLiteral("STOP 未发送，仍保留本次采集与写盘"));
    }
    return ok;
}
