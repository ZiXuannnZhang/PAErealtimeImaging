#include "PaimageAcquisition/TraceBundle.h"
#include "PaimageAcquisition/TraceWriter.h"
#include "PaimageAcquisition/TimingWriter.h"
#include "PaimageAcquisition/LoopLog.h"
#include "DiagnosticRecorder.h"
#include "DiagnosticStorage.h"
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QHash>
#include <QSet>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>
namespace paimage {
namespace {
QByteArray read(const QString& name){QFile f(name);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray{};}
QJsonObject object(const QString& name){return QJsonDocument::fromJson(read(name)).object();}
QString cutPath(const std::filesystem::path& path){
    return QDir::cleanPath(QDir(QString::fromStdWString(path.wstring())).absolutePath());
}

// All copies of a queued request share a single handoff (or cancellation).
struct TraceExportIntent {
    std::mutex mutex;
    std::shared_ptr<diagnostic_storage::ExportIntent> pending;

    std::shared_ptr<diagnostic_storage::ExportIntent> take(){
        std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(pending,nullptr);
    }
};

bool writeAttachmentManifest(const DiagnosticRecorder::BundleSink& sink, QString* error,
                             qint64 start, qint64 end, const QString& status, bool incomplete,
                             const QJsonArray& issues, const QJsonArray& runs = {},
                             const QJsonArray& skipped = {}, const QJsonArray& files = {})
{
    const QJsonObject manifest{{"schemaVersion",2},{"backendId","paimage-derived"},
        {"requestedStartMs",start},{"fixedEndMs",end},{"attachmentStatus",status},
        {"traceIncomplete",incomplete},{"attachmentIssues",issues},{"runs",runs},
        {"skippedRuns",skipped},{"files",files},
        {"coverageNote","Window clipping is explicit; missing pre-window object anchors remain unknown. Callback returns do not prove disk durability or completed reconstruction."}};
    if (sink("paimage/manifest.json",QJsonDocument(manifest).toJson())) return true;
    if (error && error->isEmpty()) *error = QStringLiteral("PAimage manifest ZIP write failed");
    return false;
}

void describeQueueDropScope(QJsonObject& summary, bool capturedAtCut = false)
{
    const auto count=summary.value("queueDropped").toInteger(-1);
    if (count<0) return;
    summary.insert("queueDropScope",capturedAtCut?"run_through_cut":"source_run");
    summary.insert("queueDroppedInRequestedWindow",
        count==0 && !summary.value("counterExhausted").toBool()?QJsonValue(0):QJsonValue());
}

struct LoopFileExport {
    qint64 bytes = -1;
    quint64 selected = 0, filtered = 0, afterCut = 0;
    QString exportedName;
    bool formatError = false;
};

struct LoopWindowCoverage {
    QJsonValue covered;
    QString status;
    QJsonArray windows;
    bool incomplete = false;
    bool sourceWindowFailure = false;
};

struct LoopWindowBounds {
    qint64 first = -1, last = -1;
    bool invalid = false;

    bool known() const { return !invalid && first >= 0 && last >= 0; }
    bool contains(quint64 timeNs) const {
        return !known() || (quint64(first) <= timeNs && timeNs <= quint64(last));
    }
};

LoopWindowBounds loopWindowBounds(const QJsonObject &window)
{
    const auto first = window.value("startNs").toInteger(-1);
    const auto last = window.value("endNs").toInteger(-1);
    return {first,last,(window.contains("startNs") && first < 0) ||
        (window.contains("endNs") && last < 0) || (first >= 0 && last >= 0 && first > last)};
}

struct LoopExportRange {
    qint64 wall, mono, start, end;
    bool anchorKnown;

    qint64 wallTime(qint64 timeNs) const { return wall + (timeNs - mono) / 1000000; }

    QJsonValue intersects(const LoopWindowBounds &bounds) const {
        if (!anchorKnown || !bounds.known()) return QJsonValue::Null;
        return wallTime(bounds.first) <= end && wallTime(bounds.last) >= start;
    }
};

LoopWindowCoverage checkLoopWindows(const QJsonObject &summary, const LoopExportRange &range,
                                   const QJsonArray &windows, const QList<LoopWindowBounds> &bounds,
                                   const QHash<QString, LoopFileExport> &files, bool formatError)
{
    LoopWindowCoverage result;
    if (!summary.value("windows").isArray()) {
        const bool writeFailed = summary.value("writeFailed").toBool();
        const bool budgetExhausted = summary.value("budgetExhausted").toBool();
        result.incomplete = true;
        result.status = writeFailed ? "write_failed" :
            budgetExhausted ? "budget_omitted" : "window_inventory_unavailable";
        return result;
    }
    bool matches = !formatError && summary.value("recordBytes").toInt() == sizeof(LoopRecord);
    bool budget = false, writeFailure = false;
    bool hasBudgetWindow = false, hasWriteFailureWindow = false;
    bool truncated = false;
    bool hasRequestedWindow = false;
    qint64 expectedRecords = 0;
    QSet<QString> expected;
    QSet<qint64> ids;
    for (qsizetype i = 0; i < windows.size(); ++i) {
        const auto window = windows[i].toObject();
        const auto &interval = bounds[i];
        const auto id = window.value("windowId").toInteger(-1);
        const auto count = window.value("recordCount").toInteger(-1);
        const auto bytes = window.value("bytes").toInteger(-1);
        const auto name = window.value("file").toString();
        const auto canonical = QStringLiteral("looplog-window-%1.bin").arg(id);
        const bool isTruncated = window.value("preWindowTruncated").toBool() ||
            window.value("beforeListenerStart").toBool() || window.value("postWindowTruncated").toBool() ||
            window.value("windowTruncated").toBool();
        const auto requested = range.intersects(interval);
        const bool intersects = requested.toBool(true);
        hasRequestedWindow |= intersects;
        truncated |= intersects && isTruncated;
        QJsonObject detail{{"windowId", id}, {"sourceFile", name}, {"truncated", isTruncated},
                           {"inRequestedWindow", requested},
                           {"timeBoundsStatus",interval.invalid?"invalid":interval.known()?"known":"unknown"}};
        QString status;
        if (id <= 0 || ids.contains(id) || count < 0 || bytes < 0 ||
            bytes % sizeof(LoopRecord) || bytes / qint64(sizeof(LoopRecord)) != count ||
            (!name.isEmpty() && name != canonical) || interval.invalid) {
            status = "invalid_manifest";
            matches = false;
        } else if (window.value("budgetOmitted").toBool()) {
            status = "budget_omitted";
            hasBudgetWindow = true;
            budget |= intersects;
        } else if (count == 0) {
            status = "not_retained_by_policy";
        } else if (name.isEmpty()) {
            status = "write_failed";
            hasWriteFailureWindow = true;
            writeFailure |= intersects;
            matches &= !intersects;
        } else {
            expected.insert(name);
            if (count > (std::numeric_limits<qint64>::max)() - expectedRecords)
                matches = false;
            else
                expectedRecords += count;
            const auto file = files.value(name);
            detail.insert("exportFile", file.exportedName);
            detail.insert("exportRecords", qint64(file.selected));
            detail.insert("exportFilteredRecords", qint64(file.filtered));
            detail.insert("exportAfterCutRecords", qint64(file.afterCut));
            if (file.bytes < 0) status = "missing_or_unreadable";
            else if (file.bytes != bytes || file.formatError) status = "corrupt";
            else status = isTruncated ? "truncated" : "verified";
            matches &= !intersects || (file.bytes == bytes && !file.formatError);
        }
        ids.insert(id);
        detail.insert("status", status);
        result.windows.append(detail);
    }
    // A completed inventory must also account for every on-disk window.
    for (auto it = files.cbegin(); it != files.cend(); ++it)
        if (!expected.contains(it.key())) matches = false;
    if (summary.value("recordsWritten").isDouble())
        matches &= summary.value("recordsWritten").toInteger(-1) == expectedRecords;
    // Run-wide flags with no supporting inventory entry cannot be scoped.
    const bool sourceBudget = summary.value("budgetExhausted").toBool();
    const bool sourceWriteFailure = summary.value("writeFailed").toBool();
    budget |= sourceBudget && !hasBudgetWindow;
    writeFailure |= sourceWriteFailure && !hasWriteFailureWindow;
    result.sourceWindowFailure = (sourceBudget && hasBudgetWindow) ||
        (sourceWriteFailure && hasWriteFailureWindow);
    result.covered = matches;
    result.incomplete = !matches || budget || writeFailure || truncated;
    if (writeFailure) result.status = "write_failed";
    else if (budget) result.status = "budget_omitted";
    else if (!matches || truncated) result.status = "window_data_incomplete";
    else if (summary.value("openWindowPending").toBool()) result.status = "open_window_pending";
    else if (windows.isEmpty() && summary.value("queueDropped").toDouble()>0) result.status = "queue_dropped";
    else if (windows.isEmpty() && summary.value("burstMarkEpochs").toInteger() == 0) result.status = "no_burst";
    else if (!hasRequestedWindow || files.isEmpty()) result.status = "not_retained_by_policy";
    else result.status = "windows_retained";
    return result;
}
}
void installTraceBundle(const QString& root,const QString& toolsDirectory){
    const auto traceRoot=QDir::cleanPath(QDir(root).absolutePath());
    DiagnosticRecorder::setBundleCapture([root=traceRoot,toolsDirectory](qint64 start,qint64 end){
        const auto capturedAt=QDateTime::currentMSecsSinceEpoch();
        const auto fixedEnd=qMin(end,capturedAt);
        // Register before observing the live writers: a writer can stop as soon
        // as its fence is captured, making its run eligible for pruning.
        auto intent=std::make_shared<TraceExportIntent>();
        intent->pending=diagnostic_storage::registerExportIntent(root);
        if(!intent->pending){
            return DiagnosticRecorder::BundleExtension([start,fixedEnd](const DiagnosticRecorder::BundleSink& sink,QString* error){
                return writeAttachmentManifest(sink,error,start,fixedEnd,"unavailable",true,
                    {QJsonObject{{"code","export_intent_unavailable"},{"message",QStringLiteral("无法保护 PAimage 诊断目录")}}});
            });
        }
        // File reads, writer flush waits, filtering and hashing run in the exporter.
        auto cuts=TraceWriter::captureCuts();
        auto timingCuts=TimingWriter::captureCuts();
        auto loopCuts=LoopLog::captureCuts();
        return DiagnosticRecorder::BundleExtension([root,toolsDirectory,start,end=fixedEnd,intent=std::move(intent),cuts=std::move(cuts),timingCuts=std::move(timingCuts),loopCuts=std::move(loopCuts)]
            (const DiagnosticRecorder::BundleSink& sink,QString* error){
            auto pending=intent->take();
            if(!pending){
                if(error)*error=QStringLiteral("PAimage 诊断导出请求已使用，请重新发起导出");
                return false;
            }
            const QFileInfo rootInfo(root);
            const bool rootExists=rootInfo.exists()||rootInfo.isSymLink()||rootInfo.isJunction();
            const auto lease=rootInfo.isDir()&&rootInfo.isReadable()&&!rootInfo.isSymLink()&&!rootInfo.isJunction()
                ? diagnostic_storage::awaitExportLease(root) : nullptr;
            if(rootExists&&!lease){
                return writeAttachmentManifest(sink,error,start,end,"unavailable",true,
                    {QJsonObject{{"code","source_lease_unavailable"},{"message",QStringLiteral("无法锁定或读取 PAimage 诊断目录")}}});
            }
            pending.reset();

            // Check captured identities independently of the directory listing.
            // Paths outside this root belong to a different trace bundle.
            QSet<QString> knownRuns;
            const auto rememberRuns=[&](const auto& streamCuts){
                for(const auto& cut:streamCuts){
                    const auto path=cutPath(cut.root);
                    if(QFileInfo(path).path()==root)knownRuns.insert(QFileInfo(path).fileName());
                }
            };
            rememberRuns(cuts);
            rememberRuns(timingCuts);
            rememberRuns(loopCuts);
            if (!rootExists && !knownRuns.isEmpty()) {
                return writeAttachmentManifest(sink,error,start,end,"unavailable",true,
                    {QJsonObject{{"code","source_root_missing"},{"message",QStringLiteral("已登记的 PAimage 诊断目录已丢失")}}});
            }
            const QDir traceDir(root);
            const auto dirs=lease?traceDir.entryList(QDir::Dirs|QDir::NoDotAndDotDot,QDir::Name):QStringList{};
            QJsonArray runs,files,skippedRuns,attachmentIssues;
            bool bundleIncomplete=false;
            QHash<QString,QJsonObject> knownMetadata;
            auto knownNames=knownRuns.values();
            knownNames.sort();
            for(const auto& dir:knownNames){
                const QString path=traceDir.filePath(dir);
                const QFileInfo runInfo(path),configInfo(QDir(path).filePath("run-config.json"));
                const bool runReadable=dirs.contains(dir)&&runInfo.isReadable()&&!runInfo.isSymLink()&&!runInfo.isJunction();
                auto metadata=runReadable&&
                    configInfo.isFile()&&!configInfo.isSymLink()&&!configInfo.isJunction()
                    ? object(configInfo.filePath()) : QJsonObject{};
                if(metadata.value("runId").toString()!=dir){
                    const auto code=runReadable?"run_config_unreadable":"run_directory_unavailable";
                    skippedRuns.append(QJsonObject{{"runId",dir},{"reason",code}});
                    attachmentIssues.append(QJsonObject{{"code",code},{"runId",dir},
                        {"message",QStringLiteral("无法读取已登记的 PAimage 诊断运行：%1").arg(dir)}});
                    bundleIncomplete=true;
                    continue;
                }
                knownMetadata.insert(dir,std::move(metadata));
            }
            auto write=[&](const QString& name,const QByteArray& bytes){
                if(!sink(name,bytes)){if(error&&error->isEmpty())*error="PAimage trace ZIP write failed";return false;}
                files.append(QJsonObject{{"path",name},{"bytes",double(bytes.size())},
                    {"sha256",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())}});return true;
            };
            for(const auto& dir:dirs){
                const auto runInfo=QFileInfo(QDir(root).filePath(dir));
                if(runInfo.isSymLink()||runInfo.isJunction())continue;
                const QString path=traceDir.filePath(dir);
                const auto saved=knownMetadata.constFind(dir);
                if (knownRuns.contains(dir) && saved==knownMetadata.cend()) continue;
                auto metadata=saved==knownMetadata.cend()?object(QDir(path).filePath("run-config.json")):saved.value();
                if(metadata.isEmpty())continue;
                const qint64 wall=metadata.value("wallAnchorMs").toInteger(0);
                bool monoValid=false;
                const auto monoValue=metadata.value("monotonicAnchorNs");
                const qint64 mono=monoValue.isString()
                    ? monoValue.toString().toLongLong(&monoValid) : monoValue.toInteger(0);
                const bool anchorKnown=wall>0 && wall<=(std::numeric_limits<qint64>::max)()-
                    (std::numeric_limits<qint64>::max)()/1000000 &&
                    mono>0 && (!monoValue.isString() || monoValid);
                // This producer writes the anchors before constructing the receive backend.
                const bool trustedStart=anchorKnown && metadata.value("schemaVersion").toInt()==3 &&
                    metadata.value("backendId")=="paimage-receiver-diagnostics" && metadata.value("runId")==dir;
                if (trustedStart && wall>end) continue;
                const auto rangeStatus=trustedStart?"known_start":"unknown";
                const auto enabledState=[&](const char* key){
                    const auto value=metadata.value(key);
                    return value.isBool()?value:QJsonValue(QJsonValue::Null);
                };
                const auto timingEnabled=enabledState("timingEnabled"),loopEnabled=enabledState("loopLogEnabled");
                const auto hasCut=[&](const auto& streamCuts){
                    for(const auto& cut:streamCuts)
                        if(cutPath(cut.root)==path)return true;
                    return false;
                };
                const bool timingEvidence=hasCut(timingCuts)||QFileInfo::exists(QDir(path).filePath("timing-summary.json"))||
                    !QDir(path).entryList({"timing-*.bin"},QDir::Files).isEmpty();
                const auto loopCut = std::find_if(loopCuts.cbegin(),loopCuts.cend(),
                    [&](const auto& cut) { return cutPath(cut.root)==path; });
                const bool loopLive = loopCut!=loopCuts.cend();
                const auto loopSummaryPath = QDir(path).filePath("looplog-summary.json");
                const bool loopFlushed = !loopLive || loopCut->flush();
                const auto storedLoopSummary = object(loopSummaryPath);
                QJsonObject loopSummary;
                QStringList loopNames;
                if (loopLive) {
                    // Through the cut we have both the queued sequence limit
                    // and the matching window inventory, even after STOP.
                    // The disk summary can contain later run-wide failures.
                    loopSummary = {{"schemaVersion",2},{"mode","rolling-burst-windows"},
                        {"recordBytes",int(sizeof(LoopRecord))},{"recordsIssued",double(loopCut->sequence)},
                        {"queueDropped",double(loopCut->dropped)},{"counterExhausted",loopCut->counterExhausted}};
                    for (const auto* key : {"queueAllocatedBytes","segmentBudgetBytes","segmentRecordBudget",
                         "segmentTailBytes","totalBudgetBytes","totalRecordBudget","totalTailBytes",
                         "continuousListenerLoopLog","preWindowSeconds","postWindowSeconds",
                         "rollingWindowMaxBytes","frozenWindowBudgetBytes","qpcFrequency","anchors"}) {
                        if (storedLoopSummary.contains(key)) loopSummary.insert(key,storedLoopSummary.value(key));
                    }
                    const auto inventory = QJsonDocument::fromJson(
                        QByteArray::fromStdString(loopCut->windowInventory())).object();
                    for (auto entry=inventory.constBegin();entry!=inventory.constEnd();++entry)
                        loopSummary.insert(entry.key(),entry.value());
                    for (const auto& entry:inventory.value("windows").toArray()) {
                        const auto name=entry.toObject().value("file").toString();
                        if (!name.isEmpty()) loopNames.append(name);
                    }
                } else {
                    loopSummary = storedLoopSummary;
                    loopNames = QDir(path).entryList({"looplog-*.bin"},QDir::Files);
                }
                const bool hasWindowFiles = std::any_of(loopNames.cbegin(), loopNames.cend(),
                    [](const QString &name) { return name.startsWith(QStringLiteral("looplog-window-")); });
                const bool loopWindowMode = loopSummary.value("mode") == QStringLiteral("rolling-burst-windows") ||
                    (loopSummary.value("mode").toString().isEmpty() && hasWindowFiles);
                const bool loopEvidence = loopLive || QFileInfo::exists(loopSummaryPath) || !loopNames.isEmpty();
                const quint64 loopBoundary = loopLive ? loopCut->sequence : quint64(loopSummary.value("recordsIssued").toDouble());
                const bool loopBoundaryKnown = loopLive || loopSummary.contains("recordsIssued");
                const bool loopDropped = loopSummary.value("queueDropped").toDouble()>0 ||
                    loopSummary.value("counterExhausted").toBool();
                const bool timingMissing=timingEnabled.isBool()&&timingEnabled.toBool()&&!timingEvidence;
                const bool loopMissing=loopEnabled.isBool()&&loopEnabled.toBool()&&!loopEvidence;
                if(!anchorKnown && start!=std::numeric_limits<qint64>::min()){
                    const auto binary=QDir(path).entryList({"trace-*.bin","timing-*.bin"},QDir::Files);
                    const auto traceInfo=object(QDir(path).filePath("trace-summary.json"));
                    const auto timingInfo=object(QDir(path).filePath("timing-summary.json"));
                    const auto hasEvidence=[](const QJsonObject& info,const char* key){
                        return info.value(key).toBool()||info.value("recordsIssued").toDouble()>0;
                    };
                    const bool loopAnchorNeeded = loopWindowMode
                        ? !loopNames.isEmpty() || loopDropped || !loopFlushed ||
                            loopSummary.value("loopLogIncomplete").toBool() || !loopSummary.value("windows").toArray().isEmpty()
                        : !loopNames.isEmpty() || hasEvidence(loopSummary,"loopLogIncomplete");
                    if(!binary.isEmpty()||hasEvidence(traceInfo,"traceIncomplete")||
                       hasEvidence(timingInfo,"timingIncomplete")||loopAnchorNeeded||timingMissing||loopMissing){
                        skippedRuns.append(QJsonObject{{"runId",metadata.value("runId")},{"reason","missing_time_anchor"},
                            {"runTimeRangeStatus",rangeStatus},
                            {"timingEnabled",timingEnabled},{"loopLogEnabled",loopEnabled},
                            {"timingMissing",timingMissing},{"loopLogMissing",loopMissing},
                            {"timingIncomplete",timingMissing||hasEvidence(timingInfo,"timingIncomplete")},
                            {"loopLogIncomplete",loopMissing||loopAnchorNeeded}});
                        bundleIncomplete=true;
                        continue;
                    }
                    if (!loopWindowMode) continue;
                }
                auto summary=object(QDir(path).filePath("trace-summary.json"));
                quint64 boundary=quint64(summary.value("recordsIssued").toDouble());bool flushed=!summary.isEmpty(),boundaryKnown=summary.contains("recordsIssued");
                for(const auto& cut:cuts)if(cutPath(cut.root)==path){boundary=cut.sequence;boundaryKnown=true;flushed=cut.flush();break;}
                bool traceBad=false;
                quint64 selected=0,filtered=0,maxSequence=0;int part=0;
                qint64 firstMs=std::numeric_limits<qint64>::max(),lastMs=std::numeric_limits<qint64>::min();
                QJsonArray runFiles;
                auto names=QDir(path).entryList({"trace-*.bin"},QDir::Files,QDir::Name);
                std::sort(names.begin(),names.end(),[](const QString& a,const QString& b){return a.mid(6).section('.',0,0).toInt()<b.mid(6).section('.',0,0).toInt();});
                for(const auto& name:names){
                    QByteArray bytes=read(QDir(path).filePath(name)),chosen;chosen.reserve(bytes.size());
                    if(bytes.size()%64)traceBad=true;
                    for(qsizetype at=0;at+64<=bytes.size();at+=64){TraceRecord r;std::memcpy(&r,bytes.constData()+at,64);
                        if(boundaryKnown&&r.sequence>boundary)continue;maxSequence=std::max(maxSequence,quint64(r.sequence));
                        const qint64 time=anchorKnown?wall+(qint64(r.monotonicNs)-mono)/1000000:0;
                        if(anchorKnown&&(time<start||time>end)){++filtered;continue;}
                        chosen.append(bytes.constData()+at,64);++selected;
                        if(anchorKnown){firstMs=std::min(firstMs,time);lastMs=std::max(lastMs,time);}
                    }
                    if(!chosen.isEmpty()){const QString out=QString("paimage/%1/trace-%2.bin").arg(dir).arg(part++);
                        if(!write(out,chosen))return false;runFiles.append(out);}
                }
                auto timingSummary=object(QDir(path).filePath("timing-summary.json"));
                bool timingFlushed=true, timingLive=false;
                quint64 timingBoundary=0;
                for(const auto& cut:timingCuts)
                    if(cutPath(cut.root)==path){
                        timingLive=true;timingBoundary=cut.sequence;timingFlushed=cut.flush();break;
                    }
                if(!timingLive)timingBoundary=quint64(timingSummary.value("recordsIssued").toDouble());
                const bool timingBoundaryKnown=timingLive||timingSummary.contains("recordsIssued");
                auto timingNames=QDir(path).entryList({"timing-*.bin"},QDir::Files,QDir::Name);
                std::sort(timingNames.begin(),timingNames.end(),[](const QString& a,const QString& b){
                    return a.mid(7).section('.',0,0).toInt()<b.mid(7).section('.',0,0).toInt();
                });
                int timingPart=0;quint64 timingSelected=0,timingFiltered=0;
                bool timingBad=false;
                for(const auto& name:timingNames){
                    const QByteArray bytes=read(QDir(path).filePath(name));
                    QByteArray chosen;
                    if(bytes.size()%sizeof(TimingRecord))timingBad=true;
                    for(qsizetype at=0;at+qsizetype(sizeof(TimingRecord))<=bytes.size();at+=sizeof(TimingRecord)){
                        TimingRecord r;std::memcpy(&r,bytes.constData()+at,sizeof(r));
                        if(timingBoundaryKnown&&r.sequence>timingBoundary)continue;
                        const auto first=qMin(r.startNs,r.endNs),last=qMax(r.startNs,r.endNs);
                        if(anchorKnown && (wall+(qint64(last)-mono)/1000000<start ||
                                           wall+(qint64(first)-mono)/1000000>end)){
                            ++timingFiltered;continue;
                        }
                        chosen.append(bytes.constData()+at,sizeof(r));++timingSelected;
                    }
                    if(!chosen.isEmpty()){
                        const auto out=QString("paimage/%1/timing-%2.bin").arg(dir).arg(timingPart++);
                        if(!write(out,chosen))return false;runFiles.append(out);
                    }
                }
                const QString prefix="paimage/"+dir+"/";
                std::sort(loopNames.begin(),loopNames.end(),[](const QString& a,const QString& b){
                    return a.section('-',-1).section('.',0,0).toInt()<b.section('-',-1).section('.',0,0).toInt();
                });
                int loopPart=0; quint64 loopSelected=0,loopFiltered=0,loopAfterCut=0; bool loopBad=false;
                QHash<QString, LoopFileExport> loopFiles;
                const LoopExportRange loopRange{wall,mono,start,end,anchorKnown};
                const auto windowEntries=loopSummary.value("windows").toArray();
                QList<LoopWindowBounds> windowBounds;
                QHash<QString, LoopWindowBounds> fileBounds;
                if (loopWindowMode) {
                    for (const auto& entry : windowEntries) {
                        const auto window = entry.toObject();
                        const auto name = window.value("file").toString();
                        const auto bounds=loopWindowBounds(window);
                        windowBounds.append(bounds);
                        if (name.isEmpty()) continue;
                        if (fileBounds.contains(name)) fileBounds[name]={-1,-1,true};
                        else fileBounds.insert(name,bounds);
                    }
                }
                for(const auto& name:loopNames){
                    auto &file = loopFiles[name];
                    const auto bounds=fileBounds.value(name);
                    const bool inRange=loopRange.intersects(bounds).toBool(true);
                    const QFileInfo info(QDir(path).filePath(name));
                    QFile input(info.filePath());
                    if (!info.exists() && !info.isSymLink() && !info.isJunction()) continue;
                    if (!info.isFile() || info.isSymLink() || info.isJunction() ||
                        !input.open(QIODevice::ReadOnly)) { loopBad |= inRange; continue; }
                    const auto bytes = input.readAll();
                    if (input.error() != QFileDevice::NoError) { loopBad |= inRange; continue; }
                    file.bytes = bytes.size();
                    file.formatError = bytes.size() % sizeof(LoopRecord) != 0;
                    QByteArray chosen;
                    constexpr qsizetype recordBytes = sizeof(LoopRecord);
                    for(qsizetype at=0;at+recordBytes<=bytes.size();at+=recordBytes){LoopRecord r;std::memcpy(&r,bytes.constData()+at,recordBytes);
                        if(loopBoundaryKnown&&r.sequence>loopBoundary){++file.afterCut;continue;}
                        if (loopWindowMode && (!r.sequence || r.timeNs > quint64((std::numeric_limits<qint64>::max)()) ||
                                              r.kind < uint16_t(LoopKind::Loop) ||
                                              r.kind > uint16_t(LoopKind::ControlMark))) {
                            file.formatError = true;
                            continue;
                        }
                        const qint64 time=anchorKnown?loopRange.wallTime(qint64(r.timeNs)):0;
                        if (!bounds.contains(r.timeNs)) {
                            file.formatError = true;
                            if (inRange || (time>=start && time<=end)) loopBad = true;
                            continue;
                        }
                        if(anchorKnown&&(time<start||time>end)){++file.filtered;continue;}
                        chosen.append(bytes.constData()+at,recordBytes);++file.selected;}
                    loopSelected += file.selected; loopFiltered += file.filtered;
                    loopAfterCut += file.afterCut; loopBad |= inRange && file.formatError;
                    if(!chosen.isEmpty()){
                        file.exportedName = QString("paimage/%1/looplog-%2.bin").arg(dir).arg(loopPart++);
                        if(!write(file.exportedName,chosen))return false;
                        runFiles.append(file.exportedName);
                    }
                }
                const bool traceExpected=metadata.value("diagnosticTraceEnabled").toBool(true);
                if(!boundaryKnown)boundary=maxSequence;
                const bool traceCountCovered=!boundaryKnown||selected+filtered==boundary;
                const bool traceFailure=traceBad||(traceExpected&&(!flushed||!anchorKnown||
                    summary.value("traceIncomplete").toBool()||!traceCountCovered));
                const bool traceIncomplete=traceFailure||(traceExpected&&filtered>0);
                const bool timingCountCovered=!timingBoundaryKnown||timingSelected+timingFiltered==timingBoundary;
                const bool timingPresent=timingEvidence||timingMissing;
                const bool timingIncomplete=timingMissing||(timingPresent&&(timingSummary.value("timingIncomplete").toBool()||
                    !timingFlushed||timingBad||!anchorKnown||!timingCountCovered));
                auto coverage = loopWindowMode ? checkLoopWindows(loopSummary,loopRange,windowEntries,windowBounds,loopFiles,loopBad)
                                               : LoopWindowCoverage{};
                // Schema 1 used continuous files. Only that legacy contract
                // ties recordsIssued to the on-disk record count.
                const bool legacyCount = !loopWindowMode && loopSummary.value("mode").toString().isEmpty() &&
                    loopSummary.value("schemaVersion").toInt(1) == 1 && loopBoundaryKnown;
                if (legacyCount) coverage.covered = loopSelected + loopFiltered == loopBoundary;
                const bool loopPresent=loopEvidence||loopMissing;
                const bool sourceLoopIncomplete = loopSummary.value("loopLogIncomplete").toBool();
                const bool unscopedLoopFailure = (sourceLoopIncomplete && !coverage.sourceWindowFailure) ||
                    loopSummary.value("writerUnwritten").toDouble()>0 || loopSummary.value("tailBytesOmitted").toDouble()>0;
                const bool loopStreamIncomplete=loopMissing||(loopPresent&&(unscopedLoopFailure||
                    loopDropped||loopBad||!loopFlushed||coverage.incomplete||
                    (coverage.covered.isBool()&&!coverage.covered.toBool())||
                    (!anchorKnown&&(loopSelected||loopFiltered))));
                const bool incomplete=traceIncomplete||timingIncomplete||loopStreamIncomplete;
                const bool noRecords = !selected && !timingSelected && !loopSelected;
                const bool skipped = noRecords && (traceFailure || timingIncomplete || loopStreamIncomplete);
                if(noRecords){
                    if(skipped){
                        skippedRuns.append(QJsonObject{{"runId",metadata.value("runId")},{"reason","no_complete_records"},
                            {"runTimeRangeStatus",rangeStatus},
                            {"traceFormatError",traceBad},{"timingFormatError",timingBad},{"loopLogFormatError",loopBad},
                            {"traceIncomplete",traceFailure},{"timingIncomplete",timingIncomplete},{"loopLogIncomplete",loopStreamIncomplete},
                            {"timingEnabled",timingEnabled},{"loopLogEnabled",loopEnabled},{"timingMissing",timingMissing},{"loopLogMissing",loopMissing},
                            {"loopLogRetentionStatus",coverage.status}});
                        bundleIncomplete=true;
                    }
                    if (!loopWindowMode) continue;
                }
                if(!write(prefix+"run-config.json",QJsonDocument(metadata).toJson()))return false;
                if(traceExpected||traceBad){
                    auto exported=summary;
                    exported.insert("recordsIssued",double(boundary));
                    exported.insert("recordsWritten",double(selected));
                    exported.insert("traceIncomplete",traceIncomplete);
                    exported.insert("exportClipped",filtered>0);
                    exported.insert("exportFilteredRecords",double(filtered));
                    exported.insert("exportFlushCompleted",flushed);
                    exported.insert("exportFormatError",traceBad);
                    exported.insert("exportCountCovered",boundaryKnown?QJsonValue(traceCountCovered):QJsonValue());
                    describeQueueDropScope(exported);
                    if(!write(prefix+"trace-summary.json",QJsonDocument(exported).toJson()))return false;
                }
                if(timingPresent){
                    if(timingLive)timingSummary.insert("recordsIssued",double(timingBoundary));
                    timingSummary.insert("exportFlushCompleted",timingFlushed);
                    timingSummary.insert("recordsWritten",double(timingSelected));
                    timingSummary.insert("exportFilteredRecords",double(timingFiltered));
                    timingSummary.insert("exportFormatError",timingBad);
                    timingSummary.insert("exportCountCovered",timingBoundaryKnown?QJsonValue(timingCountCovered):QJsonValue());
                    timingSummary.insert("timingIncomplete",timingIncomplete);
                    timingSummary.insert("exportMissing",timingMissing);
                    describeQueueDropScope(timingSummary);
                    if(!write(prefix+"timing-summary.json",QJsonDocument(timingSummary).toJson()))return false;
                }
                if(loopPresent){loopSummary.insert("exportFlushCompleted",loopFlushed);
                    if (loopSummary.contains("loopLogIncomplete"))
                        loopSummary.insert("sourceLoopLogIncomplete",sourceLoopIncomplete);
                    if (loopSummary.contains("recordsWritten"))
                        loopSummary.insert("sourceRecordsWritten", loopSummary.value("recordsWritten"));
                    loopSummary.insert("recordsWritten",double(loopSelected));loopSummary.insert("exportFilteredRecords",double(loopFiltered));
                    loopSummary.insert("exportAfterCutRecords", qint64(loopAfterCut));
                    loopSummary.insert("exportClipped", loopFiltered > 0 || loopAfterCut > 0);
                    loopSummary.insert("exportFormatError",loopBad);
                    loopSummary.insert("exportCountCovered", coverage.covered);
                    if (loopWindowMode) {
                        loopSummary.insert("mode","rolling-burst-windows");
                        loopSummary.insert("exportRetentionStatus", coverage.status);
                        loopSummary.insert("exportWindows", coverage.windows);
                    }
                    describeQueueDropScope(loopSummary,loopLive);
                    loopSummary.insert("loopLogIncomplete",loopStreamIncomplete);loopSummary.insert("exportMissing",loopMissing);
                    if(!write(prefix+"looplog-summary.json",QJsonDocument(loopSummary).toJson()))return false;}
                bundleIncomplete|=incomplete;
                if (skipped) continue;
                runs.append(QJsonObject{{"runId",metadata.value("runId")},{"recordBoundary",double(boundary)},
                    {"recordsIncluded",double(selected)},{"recordsOutsideWindow",double(filtered)},
                    {"traceIncomplete",incomplete},{"traceEnabled",traceExpected},{"timingEnabled",timingEnabled},{"loopLogEnabled",loopEnabled},
                    {"runTimeRangeStatus",rangeStatus},
                    {"timingIncomplete",timingIncomplete},{"loopLogIncomplete",loopStreamIncomplete},{"timingMissing",timingMissing},{"loopLogMissing",loopMissing},{"timingRecordsIncluded",double(timingSelected)},{"anchorKnown",anchorKnown},{"files",runFiles},
                    {"loopLogRetentionStatus",coverage.status},{"loopLogRecordsIncluded",qint64(loopSelected)},
                    {"loopLogClipped",loopFiltered>0||loopAfterCut>0},
                    {"firstIncludedMs",anchorKnown&&selected?QJsonValue(double(firstMs)):QJsonValue()},
                    {"lastIncludedMs",anchorKnown&&selected?QJsonValue(double(lastMs)):QJsonValue()}});
            }
            for(const auto& name:{QString("paimage_trace_analyze.py"),QString("paimage-trace-schema.md"),
                                   QString("startup-looplog-schema.md"),QString("startup_diagnostics_analyze.py")}){
                auto bytes=read(QDir(toolsDirectory).filePath(name));
                if(bytes.isEmpty()){
                    bundleIncomplete=true;
                    attachmentIssues.append(QJsonObject{{"code","tool_unreadable"},
                        {"message",QStringLiteral("无法读取 PAimage 分析工具或文档：%1").arg(name)}});
                }else if(!write("paimage/tools/"+name,bytes))return false;
            }
            return writeAttachmentManifest(sink,error,start,end,attachmentIssues.isEmpty()?"available":"partial",
                bundleIncomplete,attachmentIssues,runs,skippedRuns,files);
        });
    });
}
}
