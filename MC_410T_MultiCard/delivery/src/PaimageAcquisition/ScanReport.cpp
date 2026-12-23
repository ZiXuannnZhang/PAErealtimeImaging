#include "PaimageAcquisition/ScanReport.h"
#include "PaimageAcquisition/ScanJournal.h"
#if __has_include("PaimageAcquisition/BuildIdentity.h")
#include "PaimageAcquisition/BuildIdentity.h"
#else
#define PAIMAGE_GIT_SHA "unknown"
#endif
#include <QTextStream>
#include <QJsonArray>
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
    bool sealed=false;
    quint64 complete=0,official=0,late=0,rejected=0,failed=0;
    QString files,detail;
};
struct Record {
    Target target;
    QString id=uuid(), header, reason;
    int revision=0;
    bool settled=false,final=false,conflict=false;
    quint64 visible=0,filtered=0;
    std::vector<Card> cards;
    std::set<quint64> seen;
    std::vector<Run> runs;
    std::vector<quint64> starts;
    std::set<Run> plans,ends;
    void write(Journal& j,QString kind,QString text) {
        j.append(target,id,++revision,kind,text+"\n\n"+timeText()+"\n",conflict);
    }
    QString results() const {
        QString text;
        QTextStream o(&text);
        o<<"边界 "<<reason<<"，可见 "<<visible<<"，过滤 "<<filtered<<"，逻辑 "<<visible-filtered<<"\n\n";
        int i=0;
        for (auto& c:cards)
            o<<"卡 "<<++i<<" 完整帧（含起始，截至封卡） "<<c.complete<<"，正式 A/B "<<c.official
             <<"，隔离 "<<c.late<<"，分片拒收 "<<c.rejected<<"，写入未确认 "<<c.failed<<" "
             <<c.detail<<" "<<c.files<<"\n\n";
        return text;
    }
    void update(Journal& j);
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
    o<<"\n\n激光含预热，Q 延迟相对 CLK。时钟 50 MHz。\n\n"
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
void Record::update(Journal& j) {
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
    if (!settled && !reason.isEmpty() && std::all_of(cards.begin(),cards.end(),[](auto& c){return c.sealed;})) {
        settled=true;
        write(j,"capture","## 本圈采集已结算\n\n"+results()+(pending?"等待运行终值":""));
    }
    if (settled && !pending) {
        final=true;
        write(j,"summary",QString("## 最终摘要\n\n")+(ends.empty()?"控制参数及终值 unknown\n\n":"控制终值见上文，整次运行累计，不可跨圈相加。\n\n")+results());
    }
}

// The worker owns all mutable report state. Producers only post immutable facts.
class Service {
    using Task=std::function<void(Journal&)>;
    std::mutex mutex;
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
    bool exited=false;
    bool quit=false,busy=false;
    quint64 submitted=0,consumed=0,rejected=0;
    std::thread thread;
    void work() {
#ifdef SCAN_CONTROL_TEST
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
            const bool stop=quit;
            lock.unlock();
#ifdef SCAN_CONTROL_TEST
            while (holdWriter) std::this_thread::sleep_for(1ms);
#endif
            for (auto& f:tasks) {
                try { f(j); }
                catch (const std::exception& ex) { qCritical()<<"扫描写入任务异常"<<ex.what(); }
            }
            for (auto i=waiting.begin();i!=waiting.end();) {
                (*i)->update(j);
                if ((*i)->final) i=waiting.erase(i);
                else ++i;
            }
            if (stop || std::chrono::steady_clock::now()>=next) {
                j.retry();
                next=std::chrono::steady_clock::now()+500ms;
            }
            lock.lock();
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
            if (stop) return;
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
    void post(const std::shared_ptr<Record>& r,QString producer,QString detail,Task f,Run run={}) {
        std::lock_guard lock(mutex);
        if (queue.size()>=65536) { qCritical()<<"扫描报告队列溢出"<<++rejected; return; }
        if (quit) { qCritical()<<"扫描报告关闭后收到事件"<<r->id<<producer<<detail; return; }
        pending.push_back({producer,r->id,r->target.dir,detail,++produced[producer],run});
        ++submitted;
        queue.push_back(std::move(f));
#ifdef SCAN_CONTROL_TEST
        peak=std::max(peak.load(),quint64(queue.size()));
#endif
        cv.notify_all();
    }
    void noteTimeout() {
        std::unique_lock lock(mutex);
        const auto facts=pending;
        const auto cutoff=produced,done=applied;
        const auto outstanding=unresolved;
        const auto last=consumed;
        QJsonObject report{{"submitted",qint64(submitted)},{"consumed",qint64(last)},
                           {"overflow",qint64(rejected)},{"busy",busy}};
        qCritical()<<"扫描记录退出排空超时 submitted"<<submitted<<"consumed"<<consumed
                   <<"rejected"<<rejected<<"busy"<<busy;
        lock.unlock();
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
            events.append(item);
        }
        report["unconfirmed"]=events;
        QJsonObject sources,open;
        for (auto i=cutoff.begin();i!=cutoff.end();++i)
            sources[i.key()]=QJsonObject{{"submitted",qint64(i.value())},{"consumed",qint64(done.value(i.key()))}};
        for (auto i=outstanding.begin();i!=outstanding.end();++i) open[i.key()]=i.value();
        report["producers"]=sources;
        report["waitingAtLastFence"]=open;
#ifdef SCAN_CONTROL_TEST
        auto dir=QDir::tempPath()+"/diagnostics";
#else
        auto dir=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/diagnostics/scan";
#endif
        QDir().mkpath(dir);
        QSaveFile file(dir+"/"+uuid()+".unsettled");
        const auto data=QJsonDocument(report).toJson();
        if (!file.open(QIODevice::WriteOnly) || file.write(data)!=data.size() || !file.commit())
            qCritical()<<"退出待办未持久化"<<file.fileName()<<file.errorString();
        else qCritical()<<"退出未确认事件，需按原文件核对"<<file.fileName();
    }
    bool drain(int ms) {
        std::unique_lock lock(mutex);
        bool complete=cv.wait_for(lock,std::chrono::milliseconds(ms),[&]{
            return !busy && submitted==consumed && waiting.empty();
        });
        if (ms>0) qInfo()<<"scan drain submitted"<<submitted<<"consumed"<<consumed<<"overflow"<<rejected<<"complete"<<complete;
        return complete;
    }
};
static Service& service() { static Service s; return s; }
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
    service().post(r,"source",r->header,[r](Journal& j){
        service().waiting.insert(r);
        r->write(j,"start",r->header);
        r->header.clear();
    });
}
void Source::trigger(quint64 gen,qint64 first,bool filter,Run run) {
    ++visible;
    filtered+=filter;
    if (!run || first<=run->sent || std::find(runs.begin(),runs.end(),run)!=runs.end()) return;
    auto end=run->end.load();
    if ((end && first>end) || quint64(first-run->sent)/20<run->plan.pulses[7].delay) return;
    runs.push_back(run);
    starts.push_back(visible);
    auto it=records.find(gen);
    if (it!=records.end()) service().post(it->second,"control",QString::number(visible),[r=it->second,run,at=visible](Journal&){ r->runs.push_back(run); r->starts.push_back(at); },run);
}
void Source::close(quint64 gen,quint64 n,quint64 k,QString why) {
    auto it=records.find(gen);
    if (it==records.end() || k>n) return;
    service().post(it->second,"source",why+QString(" visible=%1 filtered=%2").arg(n).arg(k),[r=it->second,n,k,why](Journal& j){
        if (!r->reason.isEmpty()) return;
        r->reason=why;
        r->visible=n;
        r->filtered=k;
        r->update(j);
    });
}
void Source::fence() { records.clear(); }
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
            c.complete=e.complete;
            c.official=t.confirmed-t.fragments;
            c.detail=QString("缺口=%1 队列满=%2 不完整=%3 源缺口=%4 IO故障=%5")
                .arg(t.gap()).arg(t.queueFull).arg(t.incomplete).arg(t.sourceGap).arg(t.ioFault);
        } else if (e.kind==RowKind::RejectedFragment) ++c.rejected;
        c.late+=t.fragments;
        c.failed+=t.admitted-std::min(t.confirmed,t.admitted);
        for (auto& p:e.paths) {
            auto file=QString::fromStdString(p);
            auto rel=QDir(r->target.dir).relativeFilePath(file);
            const auto late=QString("_late/session-%1-round-%2/").arg(e.round.measurementSession).arg(e.round.roundGeneration);
            if (QDir::isAbsolutePath(rel) || (rel.contains('/') && !rel.startsWith(late))) {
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
