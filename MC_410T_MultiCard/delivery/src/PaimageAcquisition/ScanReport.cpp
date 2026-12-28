#include "PaimageAcquisition/ScanReport.h"
#include "PaimageAcquisition/ScanJournal.h"
#if __has_include("PaimageAcquisition/BuildIdentity.h")
#include "PaimageAcquisition/BuildIdentity.h"
#else
#define PAIMAGE_GIT_SHA "unknown"
#endif
#include <QCoreApplication>
#include <QTextStream>
#include <QTemporaryDir>
#include <QJsonArray>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <set>
#include <thread>

namespace paimage::scan {
using namespace std::chrono_literals;
static QString timeText() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
static QString safe(QString s) {
    return s.toHtmlEscaped().replace("|","&#124;").replace('\n',' ').replace('\r',' ');
}
struct Card {
    bool sealed=false,saveGap=false,sourceIncomplete=false;
    quint64 complete=0,official=0,unresolved=0,late=0,rejected=0,failed=0;
    QString files,detail;
};
struct Record {
    Target target;
    QString id=uuid(), header, reason;
    int revision=0;
    bool settled=false,final=false,conflict=false;
    bool syncReady=true,rawGap=false,imagingGap=false;
    std::shared_ptr<OutputLedger> output;
    quint64 visible=0,filtered=0,planned=0,span=0;
    std::vector<Card> cards;
    std::set<quint64> seen;
    std::set<QString> requestIndexes;
    std::vector<Run> runs;
    std::vector<quint64> starts;
    std::set<Run> plans,ends;
    QString lastHash,syncSummary;
    int syncState=0;
    QJsonObject proof;
    bool durable=false;
    bool published=false;
    std::shared_ptr<std::atomic<bool>> incomplete=std::make_shared<std::atomic<bool>>(false);
    template<class Sink> void write(Sink& j,QString kind,QString text) {
        // Stable bytes for the same revision on thaw and cold replay.
        text+="\n";
        lastHash=hash(text.toUtf8());
        durable=j.append(target,id,++revision,kind,text,conflict);
        proof=j.proof(target);
        published=false;
    }
    QString results() const {
        QString text;
        QTextStream o(&text);
        o<<"边界 "<<reason<<"，可见 "<<visible<<"，过滤 "<<filtered<<"，逻辑 "<<visible-filtered<<"\n\n";
        // A late worker receipt may arrive after the source facts freeze.
        if (output) {
            const bool incomplete=imagingGap || output->evicted.load() || output->discarded.load();
            o<<"同步状态 "<<syncState<<"，本圈未完整 "<<incomplete<<syncSummary;
        }
        for (const auto& link:requestIndexes) o<<link<<"\n\n";
        if (output) {
            const auto queued=output->queued.load(), consumed=output->consumed.load();
            const auto evicted=output->evicted.load(), discarded=output->discarded.load();
            const auto failed=std::any_of(cards.begin(),cards.end(),[](auto &c){
                return c.failed || c.rejected || c.late || c.unresolved || c.saveGap;
            });
            const auto partial=std::any_of(cards.begin(),cards.end(),[](auto &c){return c.sourceIncomplete;});
            if (planned && span<planned)
                o<<"部分圈，尚未观察到的计划位置 "<<planned-span<<"（不计为丢包）\n";
            o<<"同步入队/消费/淘汰/未交付 "<<queued<<"/"<<consumed<<"/"<<evicted<<"/"<<discarded
             <<"，逐卡接收 "<<(rawGap?"有缺口":partial?"有不完整帧":"已核对")<<"，正式保存 "<<(failed?"未完整":"按启用区间核对")
             <<"，成像输入 "<<(imagingGap||partial||evicted||discarded||consumed!=queued?"未完整":"已核对")
             <<"，成像块完成 未确认\n\n";
        }
        int i=0;
        for (auto& c:cards)
            o<<"卡 "<<++i<<" 完整帧（含起始，截至封卡） "<<c.complete<<"，正式 A/B "<<c.official
             <<"，隔离 "<<c.late<<"，分片拒收 "<<c.rejected<<"，写入未确认 "<<c.failed<<" "
             <<" 未归属 "<<c.unresolved<<" "<<c.detail<<" "<<c.files<<"\n\n";
        return text;
    }
    template<class Sink> void update(Sink& j);
};
static QString control(const Run& r) {
    const auto& p=r->plan;
    const auto& c=p.settings;
    QString s;
    QTextStream o(&s);
    o.setRealNumberPrecision(15);
    o<<"## 普通运行 runId="<<p.runId<<" · "<<safe(QString::fromStdString(r->port))
     <<" PAF8 v6."<<r->firmware<<" 连接 "<<r->connection<<" 操作 "<<r->operation
     <<"\n\nSTART "<<QDateTime::fromMSecsSinceEpoch(r->wallMs).toUTC().toString(Qt::ISODateWithMs)
     <<" 已确认，发送/确认 ns "<<r->sent<<"/"<<r->ack.load()
     <<"\n\n电机/DAQ/激光总开关/激光1/激光2 "<<c.switches.motor<<"/"<<c.switches.daq<<"/"
     <<c.switches.laser<<"/"<<c.switches.laser1<<"/"<<c.switches.laser2
     <<"，蜂鸣仅报警 "<<c.buzzerAlertOnly<<"，预热 "<<c.warmup.enabled<<" 设定 "<<c.warmup.seconds<<" s"
     <<"，边界 "<<p.warmupBoundaryTicks<<" ticks，"<<(c.motor.clockwise?"顺时针":"逆时针")
     <<" DIR "<<int(p.config[1])<<"，每周期/总 STEP "<<c.motor.stepsPerCycle<<"/"<<c.motor.totalSteps
     <<"，基准周期 "<<p.baseCycleTicks<<"，组内间隔 "<<p.pulses[0].period<<"，组间空隙 "<<p.groupGap
     <<" ticks，"<<(p.asyncRates?"异步":"同步");
    if (p.groups) o<<"，有限组数 "<<p.groups<<" 截止 "<<p.sequenceEnd<<" ticks";
    else o<<"，连续，直到停止";
    o<<"\n\n激光外触发 CLK 含预热，Q 仅正式窗口且延迟相对 CLK。表内同时列明设定延迟与绝对首沿。时钟 50 MHz。\n\n"
       "|输出|引脚|启用|有效|Hz|宽 μs|延迟 μs|周期 ticks|宽 ticks|绝对首沿 ticks|计划|\n"
       "|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (int i:paf8::visible) {
        const auto& a=c.channels[i];
        const auto& b=p.pulses[i];
        o<<"|"<<paf8::names[i]<<"|J3-"<<paf8::pins[i]<<"|"<<bool(b.period)<<"|"<<(a.activeLow?"低":"高")
         <<"|"<<a.frequencyHz<<"|"<<a.widthUs<<"|"<<a.delayUs<<"|"<<b.period<<"|"<<b.width<<"|"<<b.delay
         <<"|"<<(!b.period?"未启用":p.groups?QString::number(b.count):QString("连续，直到停止"))<<"|\n";
    }
    return s;
}
template<class Sink> void Record::update(Sink& j) {
    if (final) return;
    bool pending=false;
    size_t index=0;
    for (auto& r:runs) {
        auto start=starts.at(index++);
        auto end=r->end.load();
#ifdef SCAN_CONTROL_TEST
        if (delayTerminal==r->plan.runId) end=0;
#endif
        if (end && (!r->ack || (r->valid && !r->invalid[7] && !r->result.counts[7]))) {
            if (plans.erase(r)) write(j,"excluded",QString("runId=%1 确认 DAQ 为零，不计入本圈贡献。").arg(r->plan.runId));
            continue;
        }
        if (r->ack && plans.insert(r).second) write(j,"plan",control(r)+QString("\n本圈首个可关联触发位置 %1。此前区间保留原归属。\n").arg(start));
        if (!end) { pending=true; continue; }
        if (ends.insert(r).second) {
            QString s;
            QTextStream o(&s);
            o<<"## 整次运行累计，不可跨圈相加 · runId="<<r->plan.runId<<" "
             <<(!r->valid?"未确认":r->result.state==3?"DONE":"STOP IDLE")<<" ns "<<end<<"\n\n";
            for (int i:paf8::visible) o<<paf8::names[i]<<" "
                <<(r->valid && !r->invalid[i]?QString::number(r->result.counts[i]):QString("unknown"))<<" · ";
            write(j,"control",s);
        }
    }
    if (!syncReady || (output && output->queued.load() >
        output->consumed.load()+output->evicted.load()+output->discarded.load())) return;
    if (!settled && !reason.isEmpty() && std::all_of(cards.begin(),cards.end(),[](auto& c){return c.sealed;})) {
        settled=true;
        write(j,"capture","## 本圈采集已结算\n\n"+results()+(pending?"等待运行终值":""));
    }
    if (settled && !pending && !incomplete->load()) {
        final=true;
        write(j,"summary",QString("## 最终摘要\n\n")+(ends.empty()?"控制参数及终值 unknown\n\n":"控制终值见上文，整次运行累计，不可跨圈相加。\n\n")+results());
    }
}

struct Preview {
    QJsonArray blocks;
    QJsonObject proof(const Target&) const { return {}; }
    bool append(const Target&,QString,int revision,QString kind,QString body,bool) {
        blocks.append(QJsonObject{{"revision",revision},{"kind",kind},{"body",body},{"sha256",hash(body.toUtf8())}});
        return false;
    }
};
static QJsonObject binding(Record r) {
    QJsonArray runs,missing;
    for (size_t n=0;n<r.runs.size();++n) {
        const auto& run=r.runs[n];
        auto end=run->end.load();
        QJsonObject b{{"runId",qint64(run->plan.runId)},{"operation",qint64(run->operation)},
            {"connection",qint64(run->connection)},{"position",qint64(r.starts[n])},{"endNs",qint64(end)},
            {"state",!end || !run->valid?"unknown":run->result.state==3?"DONE":"STOP IDLE"}};
        if (run->ack.load()) b["plan"]=control(run);
        for (int i:paf8::visible)
            b[paf8::names[i]]=end && run->valid && !run->invalid[i] ?
                QJsonValue(qint64(run->result.counts[i])) : QJsonValue("unknown");
        runs.append(b);
    }
    for (size_t n=0;n<r.cards.size();++n) if (!r.cards[n].sealed) missing.append(int(n+1));
    QJsonObject item{{"record",r.id},{"directory",r.target.dir},{"parent",r.target.identity},
        {"header",r.header},{"revision",r.revision},{"proof",r.proof},{"lastHash",r.lastHash},
        {"capture",r.results()},{"missingCards",missing},{"runs",runs}};
    Preview preview;
    r.update(preview);
    item["blocks"]=preview.blocks;
    item["complete"]=r.final && !r.conflict && !r.incomplete->load();
    return item;
}

// The worker owns all mutable report state. Producers only post immutable facts.
class Service {
    using Task=std::function<void(Journal&)>;
    std::mutex mutex;
    // Always acquired before `mutex`; the worker thread never touches it.
    std::mutex joinMutex;
#if defined(SYNC_REPLAY_TEST) || defined(PAIMAGE_TEMP_SCAN_JOURNAL)
    QTemporaryDir journalRoot;
#endif
    std::condition_variable cv;
    std::deque<Task> queue;
    // Keep immutable evidence until the entire batch (including its journal writes)
    // has returned. Never inspect worker-owned Record fields from the GUI.
    struct Fact {
        QString producer,record,path,detail;
        quint64 number=0;
        Run run;
    };
    std::deque<Fact> pending;
    QMap<QString,quint64> produced,applied;
    QMap<QString,QString> unresolved;
    QMap<QString,std::shared_ptr<const Record>> evidence;
    QMap<QString,quint64> losses;
    bool snapshotRequested=false;
    std::deque<QString> failedEvidence;
    quint64 unpersisted=0;
    QJsonArray samples;
    quint64 logged=0;
    std::atomic<bool> saturated{false};
    std::map<QString,Run> rejectedRuns;
    static constexpr int sampleLimit=32;
    bool exited=false;
    bool quit=false,busy=false;
    quint64 submitted=0,consumed=0,rejected=0;
    std::thread thread;
    void work() {
#if defined(SYNC_REPLAY_TEST) || defined(PAIMAGE_TEMP_SCAN_JOURNAL)
        Journal j(journalRoot.path());
#elif defined(SCAN_CONTROL_TEST)
        Journal j(QDir::tempPath()+"/diagnostics");
#else
        Journal j;
#endif
        auto next=std::chrono::steady_clock::now()+500ms;
        std::unique_lock lock(mutex);
        for (;;) {
            cv.wait_for(lock,25ms,[&]{return quit || !queue.empty();});
            busy=true;
            std::deque<Task> tasks;
            tasks.swap(queue);
            saturated=false;
            const bool stop=quit;
            auto total=rejected;
            auto emitLoss=total!=logged && (stop || std::chrono::steady_clock::now()>=next);
            if (emitLoss) logged=total;
            lock.unlock();
            if (emitLoss) qCritical()<<"扫描报告队列溢出 累计"<<total;
#ifdef SCAN_CONTROL_TEST
            while (holdWriter) std::this_thread::sleep_for(1ms);
#endif
            for (auto& f:tasks) {
                try { f(j); }
                catch (const std::exception& ex) { qCritical()<<"扫描写入任务异常"<<ex.what(); }
            }
            QMap<QString,std::shared_ptr<const Record>> updated;
            for (auto i=waiting.begin();i!=waiting.end();) {
                (*i)->update(j);
                auto& r=**i;
                if (r.final && (r.durable || j.retained(r.target,r.id,r.revision,r.lastHash))) updated[r.id]={};
                else if (!tasks.empty() || !r.published || r.incomplete->load()) {
                    updated[r.id]=std::make_shared<const Record>(r);
                    r.published=true;
                }
                if (r.final || (r.incomplete->load() &&
                    std::all_of(r.runs.begin(),r.runs.end(),[](const Run& run){return run->end.load()!=0;})))
                    i=waiting.erase(i);
                else ++i;
            }
            // Persist failed records on the worker, independently of queue admission.
            for (auto it=updated.begin();it!=updated.end();++it) {
                const auto& r=it.value();
                if (r && (r->final || r->incomplete->load()) &&
                    std::all_of(r->runs.begin(),r->runs.end(),[](const Run& run){return run->end.load()!=0;}) &&
                    j.preserve(binding(*r))) it.value().reset();
            }
            if (stop || std::chrono::steady_clock::now()>=next) {
                j.retry();
                next=std::chrono::steady_clock::now()+500ms;
            }
            lock.lock();
            for (auto it=updated.cbegin();it!=updated.cend();++it) {
                if (it.value()) {
                    evidence[it.key()]=it.value();
                    if (it.value()->final || (it.value()->incomplete->load() &&
                        std::all_of(it.value()->runs.begin(),it.value()->runs.end(),[](const Run& r){return r->end.load()!=0;}))) {
                        ++unpersisted;
                        failedEvidence.push_back(it.key());
                        if (failedEvidence.size()>sampleLimit) {
                            evidence.remove(failedEvidence.front());
                            failedEvidence.pop_front();
                        }
                    }
                }
                else evidence.remove(it.key());
            }
            for (size_t i=0;i<tasks.size();++i) {
                const auto& fact=pending.front();
                applied[fact.producer]=fact.number;
                pending.pop_front();
            }
            unresolved.clear();
            for (const auto& r:waiting)
                unresolved.insert(r->id,r->target.dir+" rev="+QString::number(r->revision)+" "+r->reason);
            consumed+=tasks.size();
            busy=false;
            cv.notify_all();
            if (stop) {
                const bool missing=!snapshotRequested && (!evidence.empty() || rejected);
                if (missing) snapshotRequested=true;
                if (missing) writeTimeoutSnapshot(lock);
                else lock.unlock();
                return;
            }
        }
    }
public:
    std::set<std::shared_ptr<Record>> waiting;
    Service() { thread=std::thread([this]{
        work();
        std::lock_guard lock(mutex);
        exited=true;
        cv.notify_all();
    }); }
    // Called only after network destruction and the controller stop fence.
    bool finish() {
        std::lock_guard lock(mutex);
        if (!busy && submitted==consumed && unresolved.empty()) {
            quit=true;
            cv.notify_all();
        }
        return exited;
    }
    ~Service() {
        { std::lock_guard lock(mutex); quit=true; cv.notify_all(); }
        thread.join();
    }
    void requestShutdown() {
        std::lock_guard lock(mutex);
        quit=true;
        cv.notify_all();
    }
    bool shutdown(int timeoutMs) {
        std::lock_guard joinLock(joinMutex);
        bool done=false;
        {
            std::unique_lock lock(mutex);
            quit=true;
            cv.notify_all();
            if (!exited && timeoutMs>0)
                cv.wait_for(lock,std::chrono::milliseconds(timeoutMs),[&]{return exited;});
            done=exited;
            if (!done && !snapshotRequested && (!evidence.empty() || rejected || !pending.empty())) {
                snapshotRequested=true;
                writeTimeoutSnapshot(lock);
            }
        }
        if (done) {
            if (thread.joinable()) thread.join();
            return true;
        }
        return false;
    }
    bool full() const { return saturated.load(); }
    enum class Admission { Accepted, Full, Closed };
    Admission post(const std::shared_ptr<Record>& r,QString producer,QString detail,Task f,Run run={}) {
        std::lock_guard lock(mutex);
        const bool opening=producer=="source" && detail.startsWith("# ");
        if (queue.size()>=65536 || quit) {
            ++rejected;
            ++losses[opening?"start":producer=="source"?"close":producer];
            saturated=!quit;
            if (run && rejectedRuns.size()<sampleLimit) rejectedRuns.emplace(r->id,run);
            if (samples.size()<sampleLimit) samples.append(QJsonObject{{"record",r->id},{"producer",producer},
                {"directory",r->target.dir},{"detail",detail.left(512)}});
            if (producer!="control") r->incomplete->store(true);
            return quit ? Admission::Closed : Admission::Full;
        }
        if (run) rejectedRuns.erase(r->id);
        if (opening) evidence[r->id]=std::make_shared<const Record>(*r);
        pending.push_back({producer,r->id,r->target.dir,detail,++produced[producer],run});
        ++submitted;
        queue.push_back(std::move(f));
#ifdef SCAN_CONTROL_TEST
        peak=std::max(peak.load(),quint64(queue.size()));
#endif
        cv.notify_all();
        return Admission::Accepted;
    }
private:
    // Caller holds `mutex` and has confirmed/placed snapshotRequested = true.
    void writeTimeoutSnapshot(std::unique_lock<std::mutex>& lock) {
        const auto facts=pending;
        const auto snapshots=evidence;
        const auto counts=losses;
        const auto missed=rejectedRuns;
        const auto cutoff=produced,done=applied;
        const auto outstanding=unresolved;
        const auto last=consumed;
        QJsonObject report{{"submitted",qint64(submitted)},{"consumed",qint64(last)},
                           {"overflow",qint64(rejected)},{"busy",busy}};
        report["format"]=2;
        report["unpersisted"]=qint64(unpersisted);
        report["samples"]=samples;
        report["unlogged"]=qint64(rejected-logged);
        lock.unlock();
        QJsonObject loss;
        for (auto i=counts.cbegin();i!=counts.cend();++i) loss[i.key()]=qint64(i.value());
        report["losses"]=loss;
        QJsonArray bindings;
        for (const auto& r:snapshots) bindings.append(binding(*r));
        report["bindings"]=bindings;
        QJsonArray denied;
        for (const auto& [id,run]:missed) {
            Record r;
            r.id=id;
            r.runs={run};
            r.starts={0};
            denied.append(binding(r));
        }
        report["rejectedRuns"]=denied;
        QJsonArray events;
        auto sequence=last;
        for (const auto& f:facts) {
            QJsonObject item{{"seq",qint64(++sequence)},{"producer",f.producer},{"number",qint64(f.number)},
                             {"record",f.record},{"directory",f.path},{"event",f.detail}};
            if (f.run) {
                item["runId"]=qint64(f.run->plan.runId);
                if (f.run->ack.load()) item["plan"]=control(f.run);
                else item["start"]="unknown";
                auto end=f.run->end.load();
                item["endNs"]=qint64(end);
                if (end && f.run->valid) for (int i:paf8::visible)
                    if (!f.run->invalid[i]) item[paf8::names[i]]=qint64(f.run->result.counts[i]);
            }
            if (!f.path.isEmpty()) events.append(item);
        }
        report["unconfirmed"]=events;
        QJsonObject sources,open;
        for (auto i=cutoff.begin();i!=cutoff.end();++i)
            sources[i.key()]=QJsonObject{{"submitted",qint64(i.value())},{"consumed",qint64(done.value(i.key()))}};
        for (auto i=outstanding.begin();i!=outstanding.end();++i) open[i.key()]=i.value();
        report["producers"]=sources;
        report["waitingAtLastFence"]=open;
#if defined(SCAN_CONTROL_TEST)
        auto dir=QDir::tempPath()+"/diagnostics";
#elif defined(SYNC_REPLAY_TEST) || defined(PAIMAGE_TEMP_SCAN_JOURNAL)
        auto dir=journalRoot.path();
#else
        auto dir=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/diagnostics/scan";
#endif
        QDir().mkpath(dir);
        QSaveFile file(dir+"/"+uuid()+".unsettled");
        const auto data=QJsonDocument(report).toJson();
        QFile verify(file.fileName());
        if (!file.open(QIODevice::WriteOnly) || file.write(data)!=data.size() || !file.commit() ||
            !verify.open(QIODevice::ReadOnly) || verify.readAll()!=data)
            qCritical()<<"退出待办未持久化"<<file.fileName()<<file.errorString();
        else qCritical()<<"退出未确认事件，需按原文件核对"<<file.fileName();
    }
public:
    void noteTimeout() {
        std::unique_lock lock(mutex);
        snapshotRequested=true;
        writeTimeoutSnapshot(lock);
    }
    bool drain(int ms) {
        std::unique_lock lock(mutex);
        bool complete=cv.wait_for(lock,std::chrono::milliseconds(ms),[&]{
            return !busy && submitted==consumed && waiting.empty();
        });
        const auto sent=submitted,done=consumed,lost=rejected;
        lock.unlock();
        if (ms>0) qInfo()<<"scan drain submitted"<<sent<<"consumed"<<done<<"overflow"<<lost<<"complete"<<complete;
        return complete;
    }
};
static std::atomic<Service*> g_service{nullptr};
static void shutdownOnQtTeardown() { shutdownReports(5000); }
static Service& service() {
    static Service* const s = [] {
        auto* instance = new Service();
        g_service.store(instance, std::memory_order_release);
        if (QCoreApplication::instance()) qAddPostRoutine(shutdownOnQtTeardown);
        return instance;
    }();
    return *s;
}
void requestShutdownReports() {
    if (auto* s = g_service.load(std::memory_order_acquire)) s->requestShutdown();
}
bool shutdownReports(int timeoutMs) {
    auto* s = g_service.load(std::memory_order_acquire);
    return s ? s->shutdown(timeoutMs) : true;
}
void initializeReports() { (void)service(); }
bool drain(int ms) { return service().drain(ms); }
void noteTimeout() { service().noteTimeout(); }
bool finishReports() { return service().finish(); }
bool drained() { return drain(0); }
void Source::open(quint64 session,quint64 gen,QString capture,int cards) {
    auto r=std::make_shared<Record>();
    // A new physical round consumes at least one normalizer cache slot.
    // Writer callbacks and unresolved terminals hold independent shared references.
    while (cacheSpan && !records.empty() && gen>records.begin()->first &&
           gen-records.begin()->first>cacheSpan+1) records.erase(records.begin());
    records[gen]=r;
    r->target=request.resolve?request.resolve(session,gen):manual;
    r->cards.resize(cards);
    if (!policy.disableCount && policy.logicalTriggers && policy.logicalTriggers<=UINT64_MAX-policy.startupControls)
        r->planned=policy.logicalTriggers+policy.startupControls;
    r->runs=runs;
    r->starts=starts;
    QTextStream o(&r->header);
    o<<"# "<<safe(QFileInfo(r->target.dir).fileName())<<" · 启动参数，最终结果见文末\n\n"
     <<(request.resolve?"自动":"手动")<<" "<<(visible?"部分覆盖":"从圈首保存")<<" 起点 "<<visible
     <<" listener="<<listener<<" capture="<<capture<<" session="<<session<<" round="<<gen<<" request="<<request.request
     <<" auto="<<request.automatic<<" sessionGen="<<r->target.generation<<" section="<<section
     <<" build="<<PAIMAGE_GIT_SHA<<" · "<<timeText()<<"\n\n"
     <<"原始卡 1–"<<cards<<" A/B，"<<1000/config.sampleIntervalNs<<" MSa/s，间隔 "<<config.sampleIntervalNs
     <<" ns，时窗 "<<config.acqTimeNs<<" ns，"<<config.samplesPerTrig()<<" 点，输入 "<<config.bitsPerChannel
     <<" bit，float16，A/B 延迟 ns "<<config.delayA<<"/"<<config.delayB<<"，每卷 "<<request.count
     <<" 后缀 "<<safe(request.suffix)<<"\n\n策略 "<<policy.revision<<"，总 A-line "<<policy.totalAlines
     <<"，重叠 "<<policy.overlapAlines<<"，通道数 "<<policy.channelCount<<"，逻辑目标 "<<policy.logicalTriggers<<"，起始过滤 "<<policy.startupControls
     <<"，Count "<<!policy.disableCount<<"，Timeout "<<policy.timeoutSec<<" s\n\n"
     <<safe(imaging)<<"\n\n控制来源 unknown，后续仅追加可关联的本机运行。\n";
    o.flush();
    retry=false;
    delivered=runs.size();
    if (service().post(r,"source",r->header,[r](Journal& j){
        service().waiting.insert(r);
        r->write(j,"start",r->header);
    })!=Service::Admission::Accepted) records.erase(gen);
}
void Source::trigger(quint64 gen,qint64 first,bool filter,Run run) {
    ++visible;
    filtered+=filter;
    if (run && first>run->sent && std::find(runs.begin(),runs.end(),run)==runs.end()) {
        auto end=run->end.load();
        if ((!end || first<=end) && quint64(first-run->sent)/20>=run->plan.pulses[7].delay) {
            runs.push_back(run);
            starts.push_back(visible);
        }
    }
    submitRuns(gen);
}
void Source::submitRuns(quint64 gen) {
    auto it=records.find(gen);
    if (it==records.end() || (retry && service().full())) return;
    while (delivered<runs.size()) {
        auto run=runs[delivered];
        auto at=starts[delivered];
        if (service().post(it->second,"control",QString::number(at),[r=it->second,run,at](Journal&){
                r->runs.push_back(run);
                r->starts.push_back(at);
            },run)!=Service::Admission::Accepted) { retry=true; break; }
        retry=false;
        ++delivered;
    }
}
void Source::updateSyncSummary(quint64 gen,const RoundSyncReport& report) {
    auto it=records.find(gen);
    if (it==records.end()) return;
    QString text;
    QTextStream o(&text);
    const auto& s=report.status;
    o<<"，首次疑点/锁定 ns "<<s.firstSuspicionNs<<"/"<<s.detectedAtNs
     <<"，周期来源/周期 ns "<<int(s.periodSource)<<"/"<<s.trustedPeriodNs
     <<"，候选/直通/补发/失步拦截/已证错配/未确认/其他过滤 "
     <<s.sourceCandidates<<"/"<<s.directPassedGroups<<"/"<<s.replayedGroups<<"/"
     <<s.blockedConfirmedSkewGroups<<"/"<<s.provenMismatchedGroups<<"/"
     <<s.droppedUnconfirmedTimeoutGroups<<"/"<<s.filteredOtherGroups
     <<"，峰值/最长等待 ns "<<s.peakHeldGroups<<"/"<<s.maxReplayDelayNs
     <<"，最后可靠位置 "<<report.lastReliable<<"，首包至发布最大 ns "<<s.maxFirstToPublishDelayNs
     <<"，跨度 "<<report.span<<"，起止 ns "<<report.begin<<"/"<<report.end
     <<"，容量淘汰（含在未确认内） "<<report.capacity;
    if (s.referenceCard>=0) o<<"，参考卡 "<<s.referenceCard+1;
    o<<"\n";
    if (report.tailBlockedByLaterSkew) o<<"尾组因后续失步锁未交付\n";
    if (report.roundOriginUnknown) o<<"本圈触发序号断裂，起点未知\n";
    for (auto id:report.crossRoundCandidateIds) {
        const auto& owned=report.ownedCrossRoundIds;
        const bool owner=std::find(owned.begin(),owned.end(),id)!=owned.end();
        o<<"跨圈候选 candidateId="<<id<<(owner?" 归属":" 受影响")<<"\n";
    }
    for (const auto& [reason,n]:report.unconfirmedReasons)
        o<<"未确认原因 "<<QString::fromStdString(reason)<<" "<<n<<"\n";
    for(auto p:report.evictions) o<<"同步输出淘汰位置 "<<p<<"，帧数 "<<s.cardCount<<"\n";
    for (int i=0;i<s.cardCount;++i) {
        o<<"卡 "<<i+1;
        if(s.referenceCard>=0) o<<" 偏移 "<<(s.cardObserved[i]?QString::number(s.offsetFromReference[i]):QStringLiteral("未观测"));
        auto seq=report.sequences.find(i);
        if (seq!=report.sequences.end()) o<<" 首末号 "<<seq->second.first<<"/"<<seq->second.second;
        o<<"\n";
    }
    for (const auto& gap:report.gaps)
        o<<"卡 "<<gap.card+1<<" 共同位置缺口 "<<gap.positionBegin<<".."<<gap.positionEnd
         <<" "<<QString::fromStdString(gap.evidence)
         <<(gap.positionBegin>=report.controls?" 正式":gap.positionEnd<report.controls?" 控制":" 控制及正式")<<"\n";
    o.flush();
    service().post(it->second,"source",text,[r=it->second,text,state=int(s.state),terminal=report.terminal,
                     output=report.output,raw=!report.gaps.empty(),span=report.span,gap=report.incomplete](Journal& j){
        r->syncReady=terminal;
        r->syncState=state;
        r->output=output;
        r->span=span;
        r->rawGap=raw;
        r->imagingGap=gap;
        r->syncSummary=text;
        if (r->settled) r->write(j,"fragment","## 同步结算增补\n"+r->results());
    });
}
void Source::close(quint64 gen,quint64 n,quint64 k,QString why) {
    auto it=records.find(gen);
    if (it==records.end() || k>n) return;
    submitRuns(gen);
    if (delivered<runs.size()) it->second->incomplete->store(true);
    service().post(it->second,"source",why+QString(" visible=%1 filtered=%2").arg(n).arg(k),[r=it->second,n,k,why](Journal& j){
        if (!r->reason.isEmpty()) return;
        r->reason=why;
        r->visible=n;
        r->filtered=k;
        r->update(j);
    });
}
void Source::fence() { records.clear(); }
bool deliverIndex(const std::shared_ptr<Record>& r,const QString& path) {
    return service().post(r,"index",path,[r,path](Journal& j){
        const auto relative=QDir(r->target.dir).relativeFilePath(path);
        if (QDir::isAbsolutePath(relative)) {
            qWarning()<<"隔离索引无法生成相对链接"<<path<<r->target.dir;
            return;
        }
        const auto link=QStringLiteral("[隔离请求索引](%1)").arg(relative);
        if (!r->requestIndexes.insert(link).second) return;
        // A segment may seal the original round before its writer barrier.
        if (r->settled) r->write(j,"fragment","## 隔离请求索引增补\n\n"+link+"\n");
    })==Service::Admission::Accepted;
}
void deliver(const std::shared_ptr<Record>& r,const RawSaveReceipt& e) {
#ifdef SCAN_CONTROL_TEST
    if (intercept && intercept(r,e)) return;
#endif
    service().post(r,QString("card%1").arg(e.card+1),
        QString("kind=%1 event=%2 complete=%3 admitted=%4 confirmed=%5 fragments=%6 ioFault=%7")
            .arg(int(e.kind)).arg(e.eventId).arg(e.complete).arg(e.totals.admitted)
            .arg(e.totals.confirmed).arg(e.totals.fragments).arg(e.totals.ioFault),[r,e](Journal& j) {
        if (e.kind==RowKind::Other || e.card<0 || size_t(e.card)>=r->cards.size()) return;
        if (!r->seen.insert(e.eventId).second) return;
        auto& c=r->cards.at(e.card);
        const auto& t=e.totals;
        if (t.fragments>t.confirmed || t.confirmed>t.admitted) { qCritical()<<"分片计数无效"<<r->id; return; }
        if (e.kind==RowKind::Official) {
            if (c.sealed) { qCritical()<<"重复正式封卡"<<r->id; return; }
            c.sealed=true;
            c.saveGap=t.gap();
            c.sourceIncomplete=t.incomplete!=0;
            c.complete=e.complete;
            c.official=t.confirmed-t.fragments;
            c.detail=QString("缺口=%1 队列满=%2 不完整=%3 源缺口=%4 IO故障=%5")
                .arg(t.gap()).arg(t.queueFull).arg(t.incomplete).arg(t.sourceGap).arg(t.ioFault);
        } else if (e.kind==RowKind::RejectedFragment) ++c.rejected;
        if (e.kind==RowKind::Unresolved) c.unresolved+=t.unresolved;
        else c.late+=t.fragments;
        c.failed+=t.admitted-std::min(t.confirmed,t.admitted);
        for (auto& p:e.paths) {
            auto file=QString::fromStdString(p);
            auto rel=QDir(r->target.dir).relativeFilePath(file);
            const auto late=QString("_late/session-%1-round-%2/").arg(e.round.measurementSession).arg(e.round.roundGeneration);
            const auto prefix=QString("_unresolved/session-%1/request-").arg(e.round.measurementSession);
            bool valid=rel.startsWith(prefix) && rel.count('/')==3;
            if (valid) rel.mid(prefix.size()).section('/',0,0).toULongLong(&valid);
            if (QDir::isAbsolutePath(rel) || (e.kind==RowKind::Unresolved ? !valid :
                (rel.contains('/') && !rel.startsWith(late)))) {
                r->conflict=true;
                qCritical()<<"分卷目标与扫描记录不符"<<file<<r->target.dir;
            }
            c.files+=" "+safe(rel);
        }
        if (r->settled) r->write(j,"fragment","## 迟到分片增补 · 最新累计\n\n"+r->results());
        else r->update(j);
    });
}
}
