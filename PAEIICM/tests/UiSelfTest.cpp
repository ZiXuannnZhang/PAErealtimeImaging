#include "UiSelfTest.h"
#include "AppInfo.h"
#include "ConfigStore.h"
#include "MainWindow.h"
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMessageBox>
#include <QMouseEvent>
#include <QWheelEvent>
#include <cmath>
#include <QJsonObject>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
using namespace paf8;
namespace
{
using S = ControllerState;
#define VERIFY(x)                                                                                                      \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
            throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + " " #x);                        \
    } while (false)
void pump()
{
    QApplication::processEvents();
    QThread::msleep(4);
}
template <class F> void until(F fn)
{
    QElapsedTimer timer;
    timer.start();
    while (!fn())
    {
        if (timer.elapsed() > 4000)
            throw std::runtime_error("timeout");
        pump();
    }
}
struct Fixture
{
    std::shared_ptr<SimulatedPaf8Firmware> sim = std::make_shared<SimulatedPaf8Firmware>();
    MainWindow w;
    explicit Fixture(QString path, bool fast = true) : w(path, sim, fast)
    {
        w.show();
        pump();
    }
    auto snapshot()
    {
        return w.bridge.controller.snapshot();
    }
    void wait(S state)
    {
        until([&] { return snapshot().state == state; });
        w.refresh();
        pump();
    }
    void connectBoard()
    {
        w.link->click();
        wait(S::ConnectedIdle);
    }
    int sent(int cmd)
    {
        int count = 0;
        for (auto &f : sim->frames())
            if (f[1] == cmd)
                count++;
        return count;
    }
    QString color()
    {
        return w.link->property("connState").toString();
    }
};
void wheel(TimingChart *chart, QPoint pos, int delta)
{
    QWheelEvent event(pos, chart->mapToGlobal(pos), {}, QPoint(0, delta), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(chart, &event);
}

void interaction(TimingChart *chart)
{
    VERIFY(chart->findChildren<QPushButton *>().isEmpty() && chart->findChildren<QLineEdit *>().isEmpty());
    auto plot = chart->plotRect();
    VERIFY(plot.height() >= 56 && plot.top() == 12);
    auto center = plot.center();
    const auto full = chart->windowSpan();
    std::array<QRect, 7> rows;
    for (int i = 0; i < 7; ++i)
        rows[i] = chart->rowGeometry(i);
    wheel(chart, {10, 10}, 120);
    VERIFY(chart->windowSpan() == full);
    const long double alpha = double(center.x() - plot.left()) / plot.width();
    for (int delta : {240, -120, 0})
    {
        const auto start = chart->windowStart(), span = chart->windowSpan();
        wheel(chart, center, delta);
        VERIFY(std::abs(start + alpha * span - (chart->windowStart() + alpha * chart->windowSpan())) <= 1);
        if (delta == 0)
            VERIFY(chart->windowStart() == start && chart->windowSpan() == span);
        else
            VERIFY(delta > 0 ? chart->windowSpan() < span : chart->windowSpan() > span);
        for (int i = 0; i < 7; ++i)
            VERIFY(rows[i] == chart->rowGeometry(i) && rows[i].height() == plot.height() / 7);
    }
    auto mouse = [&](QEvent::Type type, QPoint pos) {
        QMouseEvent event(type, pos, chart->mapToGlobal(pos), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(chart, &event);
    };
    auto before = chart->windowStart();
    mouse(QEvent::MouseButtonPress, center);
    mouse(QEvent::MouseMove, center + QPoint(0, 20));
    VERIFY(before == chart->windowStart());
    mouse(QEvent::MouseMove, center + QPoint(-20, 10));
    const auto mid = chart->windowStart();
    VERIFY(before < mid);
    mouse(QEvent::MouseMove, QPoint(center.x() - 40, plot.top() - 10));
    VERIFY(mid < chart->windowStart());
    mouse(QEvent::MouseMove, QPoint(center.x() + 40, plot.bottom() + 10));
    VERIFY(chart->windowStart() < mid);
    mouse(QEvent::MouseMove, plot.topLeft());
    VERIFY(chart->windowStart() + chart->windowSpan() == full);
    mouse(QEvent::MouseMove, plot.bottomRight());
    VERIFY(chart->windowStart() == 0);
    mouse(QEvent::MouseButtonRelease, center);
    mouse(QEvent::MouseMove, plot.topLeft());
    VERIFY(chart->windowStart() == 0);
    wheel(chart, center, 12000000);
    VERIFY(chart->windowSpan() == 1 && chart->windowStart() < full);
    mouse(QEvent::MouseButtonDblClick, center);
    VERIFY(chart->windowSpan() == full && !chart->windowStart());
    auto c = ControlConfig::makeDefault();
    c.motor.totalSteps = 0;
    c.warmup.enabled = true;
    auto p = Paf8Protocol::compile(c, 7);
    mouse(QEvent::MouseButtonPress, center);
    chart->setPlan(p);
    mouse(QEvent::MouseMove, plot.topLeft() + QPoint(0, 40));
    VERIFY(!chart->windowStart() && chart->cursor().shape() != Qt::ClosedHandCursor);
    wheel(chart, center, -12000000);
    wheel(chart, center, -120);
    VERIFY(chart->windowSpan() == INT64_MAX && !chart->windowStart());
    wheel(chart, center, 120);
    before = chart->windowStart();
    mouse(QEvent::MouseButtonPress, center);
    QFocusEvent loss(QEvent::FocusOut);
    QApplication::sendEvent(chart, &loss);
    mouse(QEvent::MouseMove, center + QPoint(30, 0));
    VERIFY(chart->windowStart() == before);
    mouse(QEvent::MouseButtonDblClick, center);
    VERIFY(!chart->windowStart() && chart->windowSpan() == p.warmupBoundaryTicks + 4ULL * p.baseCycleTicks);
    chart->setPlan(Paf8Protocol::compile(ControlConfig::makeDefault(), 1));
}

void refinements(QString path, QTextStream &out)
{
    Fixture f(path, false);
    auto &w = f.w;
    f.sim->minorVersion = 8;
    f.connectBoard();
    until([&] { return f.sent(0x27) == 1; });
    w.tabs->setCurrentIndex(1);
    pump();
    interaction(w.chart);
    out << "F05 F06 F07 PASS" << Qt::endl;
    auto b = w.findChild<QCheckBox *>("checkBuzzerAlertOnly");
    VERIFY(b && b->isEnabled() && !b->isChecked());
    wheel(w.chart, w.chart->plotRect().center(), 120);
    auto span = w.chart->windowSpan();
    b->click();
    until([&] { return f.sim->buzzerAlertOnly.load(); });
    VERIFY(w.chart->windowSpan() == span && ConfigStore::load(path).buzzerAlertOnly);
    w.start->click();
    f.wait(S::Running);
    VERIFY(b->isEnabled() && !w.motorOn->isEnabled());
    wheel(w.chart, w.chart->plotRect().center(), 120);
    span = w.chart->windowSpan();
    b->click();
    until([&] { return !f.sim->buzzerAlertOnly.load(); });
    VERIFY(w.chart->windowSpan() == span && !ConfigStore::load(path).buzzerAlertOnly && f.sent(0x21) == 1);
    w.tabs->setCurrentIndex(2);
    auto table = w.findChild<QTableWidget *>("statusTable");
    auto s = f.sim->status();
    s.counts[7] = 412;
    f.sim->setStatus(s);
    until([&] { return table->item(5, 2)->text() == "412"; });
    auto polls = f.sent(0x24);
    s.counts[7] = 421;
    f.sim->setStatus(s);
    w.stop->click();
    f.wait(S::ConnectedIdle);
    auto v = f.snapshot();
    VERIFY(f.sent(0x24) == polls + 1 && v.report && !v.stale && v.report->state == 0 && v.report->runId == s.runId);
    VERIFY(Paf8Protocol::check(0x24, v.raw).counts[7] == 421 && v.report->counts[7] == 421);
    VERIFY(table->item(5, 2)->text() == "421");
    until([&] { return f.sent(0x24) > polls + 1; });
    w.refresh();
    VERIFY(table->item(5, 2)->text() == "421" && f.snapshot().raw == v.raw);
    out << "F01 F03 PASS 412 -> 421 IDLE " << w.findChild<QPlainTextEdit *>("statusDetails")->toPlainText() << Qt::endl;
}

void shots(QString path, QString prefix)
{
    QTemporaryDir sandbox;
    VERIFY(sandbox.isValid());
    auto copy = sandbox.filePath("demo.json");
    if (QFile::exists(path))
        VERIFY(QFile::copy(path, copy));
    Fixture f(copy);
    auto &w = f.w;
    auto snap = [&](QString name) {
        pump();
        pump();
        VERIFY(w.grab().save(prefix + "_" + name + ".png"));
    };
    f.sim->minorVersion = 8;
    snap("disconnected");
    f.sim->delayNext(0x20, 500);
    w.link->click();
    snap("connecting");
    f.wait(S::ConnectedIdle);
    snap("connected_channels");
    w.laser2->click();
    w.table->fields[4][0]->setText("8");
    snap("async_channels");
    w.table->fields[4][0]->setText("10");
    w.laser2->click();
    w.tabs->setCurrentIndex(1);
    snap("timing_overview");
    wheel(w.chart, w.chart->plotRect().center(), 28 * 120);
    auto edges = w.chart->visibleEdges(0);
    VERIFY(!edges.empty() && edges.size() <= 2);
    const auto plot = w.chart->plotRect();
    const auto tick = edges.back();
    for (int step : {15, 15})
    {
        const auto fraction = double(tick - w.chart->windowStart()) / w.chart->windowSpan();
        const auto x = plot.left() + qRound(fraction * plot.width());
        wheel(w.chart, QPoint(x, plot.center().y()), step * 120);
        VERIFY(w.chart->visibleEdges(0) == std::vector<uint64_t>{tick});
    }
    snap("timing_detail");
    w.motor->steps->setText("4");
    w.motor->total->setText("0");
    snap("timing_continuous");
    w.motor->total->setText("21");
    // Store the example only in the screenshot sandbox.
    w.start->click();
    f.wait(S::Running);
    f.sim->advance(11000000);
    until([&] { return f.snapshot().report.has_value(); });
    w.refresh();
    w.tabs->setCurrentIndex(2);
    snap("status_running");
    f.sim->advance(30000000);
    f.wait(S::ConnectedIdle);
    snap("status_done");
    w.motor->steps->setText("1");
    w.motor->total->setText("5");
    w.warmup->click();
    w.tabs->setCurrentIndex(1);
    snap("warmup");
    w.resize(1060, 660);
    snap("warmup_min");
    VERIFY(w.chart->plotRect().top() == 34 && w.size() == QSize(1060, 660));
    w.resize(1440, 860);
    w.motorOn->click();
    snap("no_motor");
    w.tabs->setCurrentIndex(2);
    w.start->click();
    f.wait(S::Running);
    f.sim->advance(50000000);
    until([&] { return f.snapshot().report.has_value(); });
    w.refresh();
    auto b = w.findChild<QCheckBox *>("checkBuzzerAlertOnly");
    VERIFY(b && b->isEnabled());
    b->click();
    until([&] { return f.sim->buzzerAlertOnly.load(); });
    w.refresh();
    snap("countdown");
    w.stop->click();
    f.wait(S::ConnectedIdle);
    w.warmup->click();
    w.motorOn->click();
    w.resize(1060, 660);
    w.tabs->setCurrentIndex(1);
    snap("compact_1060x660");
    w.resize(1440, 860);
    w.start->click();
    f.wait(S::Running);
    f.sim->offline = true;
    w.stop->click();
    f.wait(S::Uncertain);
    snap("uncertain_alert");
    Fixture v67(sandbox.filePath("v67.json"));
    v67.sim->minorVersion = 7;
    v67.connectBoard();
    v67.w.motorOn->click();
    v67.w.tabs->setCurrentIndex(2);
    v67.w.start->click();
    pump();
    pump();
    VERIFY(v67.snapshot().state == S::ConnectedIdle && !v67.sent(0x21));
    VERIFY(v67.w.grab().save(prefix + "_v67_blocked.png"));
}
QByteArray contents(const QString &path)
{
    QFile file(path);
    VERIFY(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

void enhancements(const QTemporaryDir &temp, QTextStream &out)
{
    Fixture f(temp.filePath("new.json"));
    auto &w = f.w;
    f.sim->minorVersion = 8;
    f.connectBoard();
    VERIFY(w.motor->summary->text().startsWith("实际输出：电机 1 + 激光 1 + DAQ"));
    w.motorOn->click();
    VERIFY(!w.motor->direction->isEnabled() && w.motor->steps->isEnabled() && w.motor->total->isEnabled());
    VERIFY(w.motor->summary->text().startsWith("实际输出：激光 1 + DAQ"));
    bool chartNoMotorHint = false;
    for (auto label : w.chart->findChildren<QLabel *>())
        if (label->text().contains("无电机模式") && !label->text().contains("STEP"))
            chartNoMotorHint = true;
    VERIFY(chartNoMotorHint);
    w.daq->click();
    VERIFY(w.motor->summary->text().startsWith("实际输出：激光 1\n"));
    w.laser->click();
    VERIFY(w.motor->error->text().contains("开启"));
    w.motorOn->click();
    VERIFY(w.motor->summary->text().startsWith("实际输出：电机 1\n"));
    w.laser->click();
    w.warmup->click();
    for (auto bad : {"0", "-1", "3601", ""})
    {
        w.seconds->setText(bad);
        w.start->click();
        VERIFY(f.sent(0x21) == 0 && w.motor->error->text().contains("预热"));
    }
    w.laser->click();
    w.start->click();
    f.wait(S::Running);
    VERIFY(!w.motorOn->isEnabled() && !w.seconds->isEnabled() && w.stop->isEnabled());
    w.stop->click();
    f.wait(S::ConnectedIdle);
    w.laser->click();
    w.seconds->setText(" 5 ");
    w.daq->click();
    VERIFY(w.motor->summary->text().contains("5.100 s") && w.motor->summary->text().contains("输入 5 s"));
    VERIFY(w.chart->visibleEdges(0).at(0) == 255005000);
    w.start->click();
    f.wait(S::Running);
    auto phase = w.findChild<QLabel *>("lblPhase");
    VERIFY(phase->text().contains("估算剩余") && phase->text().contains("PAF8 v6.8"));
    auto early = f.sim->status();
    early.counts[7] = 1;
    f.sim->setStatus(early);
    f.wait(S::ConnectedIdle);
    VERIFY(phase->text().contains("提前触发") && w.log->toPlainText().contains("提前触发"));
    auto saved = ConfigStore::load(temp.filePath("new.json"));
    VERIFY(saved.warmup.enabled && saved.warmup.seconds == 5);
    w.warmup->click();
    VERIFY(w.chart->visibleEdges(0).at(0) == 5000 && !w.motor->summary->text().contains("等待"));
    w.start->click();
    f.wait(S::Running);
    VERIFY(phase->text().contains("正式运行中"));
    w.stop->click();
    f.wait(S::ConnectedIdle);
    w.warmup->click();
    w.seconds->setText("0.01");
    w.start->click();
    f.wait(S::Running);
    until([&] { return phase->text().contains("正式运行中"); });
    w.stop->click();
    f.wait(S::ConnectedIdle);
    {
        Fixture v67(temp.filePath("v67.json"));
        v67.sim->minorVersion = 7;
        v67.connectBoard();
        v67.w.motorOn->click();
        v67.w.start->click();
        pump();
        auto boxText = v67.w.findChild<QLabel *>("statusBox")->text();
        auto phaseText = v67.w.findChild<QLabel *>("lblPhase")->text();
        auto logText = v67.w.log->toPlainText();
        VERIFY(v67.snapshot().state == S::ConnectedIdle && v67.sent(0x21) == 0);
        VERIFY(boxText.contains("PAF8 v6.8") && boxText.contains("BOOT.bin"));
        VERIFY(phaseText.contains("PAF8 v6.7") && phaseText.contains("PAF8 v6.8") && logText.contains("BOOT.bin"));
    }
    out << "A01 A07 E03 E07 E08 PASS" << Qt::endl;

    const auto path = temp.filePath("legacy.json");
    auto root = QJsonDocument::fromJson(contents(temp.filePath("new.json"))).object();
    VERIFY(root["schemaVersion"] == 2 && !root.contains("lockToQ"));
    root.remove("buzzerAlertOnly");
    {
        QFile file(path);
        auto data = QJsonDocument(root).toJson();
        VERIFY(file.open(QIODevice::WriteOnly) && file.write(data) == data.size());
    }
    VERIFY(!ConfigStore::load(path).buzzerAlertOnly);
    root.remove("switches");
    root.remove("warmup");
    root["schemaVersion"] = 1;
    root["lockToQ"] = true;
    auto channels = root["channels"].toObject();
    auto lane = [&](QString key, bool enabled, double hz) {
        auto ch = channels[key].toObject();
        ch["enabled"] = enabled;
        ch["frequencyHz"] = hz;
        channels[key] = ch;
    };
    lane("motor1", true, 8);
    lane("daqSync", true, 6);
    lane("laser1Clk", true, 10);
    lane("laser1Q", false, 10);
    lane("laser2Clk", true, 10);
    lane("laser2Q", true, 10);
    auto legacy = [&] {
        root["channels"] = channels;
        auto bytes = QJsonDocument(root).toJson();
        QFile file(path);
        VERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        return bytes;
    };
    const auto original = legacy();
    const auto backup = temp.filePath("config.v1.bak.json");
    VERIFY(!ConfigStore::load(path).buzzerAlertOnly);
    out << "F04 PASS" << Qt::endl;
    Fixture old(path);
    auto &u = old.w;
    old.connectBoard();
    u.start->click();
    VERIFY(!u.start->isEnabled() && !old.sent(0x21) && contents(path) == original && contents(backup) == original);
    VERIFY(!u.laser1->isChecked() && u.laser2->isChecked());
    auto log = u.log->toPlainText();
    VERIFY(log.contains("Ch3/Ch4") && log.contains("8 Hz") && log.contains("6 Hz") && log.contains("10 Hz"));
    u.offline->click();
    VERIFY(u.start->isEnabled());
    auto v2 = ConfigStore::load(path);
    VERIFY(!v2.switches.laser1 && v2.switches.laser2 && v2.channels[0].frequencyHz == 10 && v2.channels[7].frequencyHz == 10);
    auto json = QJsonDocument::fromJson(contents(path)).object();
    VERIFY(!json.contains("lockToQ"));
    for (auto ch : json["channels"].toObject())
        VERIFY(!ch.toObject().contains("enabled"));
    lane("laser2Clk", false, 10);
    legacy();
    ConfigStore::Migration m;
    auto mixed = ConfigStore::load(path, &m);
    VERIFY(!mixed.switches.laser && m.requiresConfirm && m.warning.contains("Ch5/Ch6") && contents(backup) == original);
    out << "E09 A08 PASS" << Qt::endl;
}

void tests(QString path, QTextStream &out)
{
    QTemporaryDir temp;
    VERIFY(temp.isValid());
    refinements(temp.filePath("refinements.json"), out);
    enhancements(temp, out);
    auto fresh = [&] { return temp.filePath(QString::number(QDateTime::currentMSecsSinceEpoch()) + ".json"); };
    {
        Fixture a(fresh());
        a.sim->busy = true;
        a.w.link->click();
        a.wait(S::Disconnected);
        VERIFY(!a.sim->isOpen() && a.w.log->toPlainText().contains("COM3"));
        a.sim->busy = false;
        a.sim->wrongVersion = true;
        a.w.link->click();
        a.wait(S::Disconnected);
        VERIFY(a.color() == "disconnected" && a.w.log->toPlainText().contains("版本不匹配"));
        a.sim->wrongVersion = false;
        a.connectBoard();
        VERIFY(a.color() == "connected");
        a.sim->offline = true;
        a.wait(S::Disconnected);
        VERIFY(a.color() == "disconnected");
        a.sim->offline = false;
        a.sim->delayNext(0x20, 450);
        a.w.link->click();
        VERIFY(a.color() == "connecting" && !a.w.link->isEnabled());
        a.w.close();
        a.wait(S::Disconnected);
        VERIFY(!a.w.isVisible() && !a.sim->isOpen());
    }
    out << "T01 PASS" << Qt::endl;
    Fixture f(path);
    auto &w = f.w;
    auto t = w.table;
    VERIFY(w.port->text() == "COM3" && w.motor->total->text() == "1000");
    auto e = t->fields[0][1];
    e->setFocus();
    e->setText("12");
    VERIFY(e->hasFocus());
    w.offline->click();
    VERIFY(!f.sim->opens() && f.sim->frames().empty() && ConfigStore::load(path).channels[0].widthUs == 12);
    {
        Fixture reload(path);
        VERIFY(reload.w.table->fields[0][1]->text() == "12");
    }
    w.activateWindow();
    pump();
    f.connectBoard();
    e->setFocus();
    e->setText("14");
    VERIFY(e->hasFocus());
    w.start->click();
    f.wait(S::Running);
    bool captured = false;
    for (auto &b : f.sim->frames())
        if (b[1] == 0x21)
            captured = b[18] == 188 && b[19] == 2 && b[20] == 0 && b[21] == 0;
    VERIFY(captured);
    w.stop->click();
    f.wait(S::ConnectedIdle);
    e->setText("bad");
    w.offline->click();
    VERIFY(w.motor->error->text().contains("宽度") && ConfigStore::load(path).channels[0].widthUs == 14);
    e->setText("14");
    {
        const auto ro = qEnvironmentVariable("PAF8_TEST_READONLY");
        Fixture bad(ro.isEmpty() ? temp.path() + "/blocked.json" : ro + "/config.json");
        bad.connectBoard();
        if (ro.isEmpty())
            VERIFY(QDir().mkdir(temp.path() + "/blocked.json"));
        else
            out << "T02 read-only directory " << ro << Qt::endl;
        bad.w.motor->total->setText("9");
        bad.w.offline->click();
        pump();
        VERIFY(bad.w.param->text().contains("已修改") && bad.w.log->toPlainText().contains("保存失败：") &&
               !bad.w.log->toPlainText().contains("已阻止启动"));
        bad.w.start->click();
        pump();
        VERIFY(bad.sent(0x21) == 0 && bad.w.param->text().contains("已修改") &&
               bad.w.log->toPlainText().contains("保存失败，已阻止启动："));
    }
    out << "T02 PASS manual=12 wire_width=700 save_failure_blocked" << Qt::endl;
    VERIFY(!w.findChild<QCheckBox *>("checkLockToQ"));
    w.laser2->click();
    for (int row = 0; row < 6; ++row)
    {
        VERIFY(t->item(row, 1)->text() == "已启用" && !t->cellWidget(row, 1));
        VERIFY(!t->fields[row][0]->isReadOnly() && t->fields[row][0]->isEnabled());
    }
    t->fields[0][0]->setText("25");
    t->fields[5][0]->setText("35");
    t->fields[2][0]->setText("100");
    t->fields[4][0]->setText("200");
    w.offline->click();
    auto saved = ConfigStore::load(path);
    VERIFY(saved.switches.laser2 && saved.channels[0].frequencyHz == 25 && saved.channels[7].frequencyHz == 35);
    w.laser->click();
    VERIFY(!w.laser2->isEnabled() && w.laser2->isChecked() && !w.warmup->isEnabled());
    for (int row = 1; row < 5; ++row)
        VERIFY(t->item(row, 1)->text() == "已关闭");
    w.laser->click();
    w.laser1->click();
    VERIFY(t->item(1, 1)->text() == "已关闭" && t->item(2, 1)->text() == "已关闭");
    w.laser2->click();
    VERIFY(w.motor->error->text().contains("选择"));
    w.laser->click();
    out << "T03 E01 E02 PASS" << Qt::endl;
    w.motor->steps->setText("4");
    w.motor->total->setText("5");
    for (int r : {0, 5})
    {
        t->fields[r][0]->setText("500000");
        t->fields[r][1]->setText(r ? "0.1" : "0.06");
        t->fields[r][2]->setText(r ? "0.2" : "0.04");
    }
    VERIFY(w.chart->visibleEdges(0) == std::vector<uint64_t>({2, 27, 52, 77, 102}));
    VERIFY(w.chart->visibleEdges(7) == std::vector<uint64_t>({10, 110}));
    w.start->click();
    f.wait(S::Running);
    f.sim->advance(200);
    f.wait(S::ConnectedIdle);
    auto table = w.findChild<QTableWidget *>("statusTable");
    auto count = [&](int r) { return table->item(r, 2)->text(); };
    VERIFY(count(0) == "5" && count(5) == "2");
    out << "T04 PASS" << Qt::endl;
    w.motor->total->setText("0");
    w.start->click();
    f.wait(S::Running);
    f.sim->advance(450);
    auto s = f.sim->status();
    s.counts[0] = UINT32_MAX;
    f.sim->setStatus(s);
    until([&] { return count(0).contains("已达计数上限"); });
    VERIFY(f.snapshot().state == S::Running);
    w.stop->click();
    f.wait(S::ConnectedIdle);
    w.motor->total->setText("5");
    w.start->click();
    f.wait(S::Running);
    w.link->click();
    f.wait(S::Disconnected);
    VERIFY(!f.sim->isOpen() && f.sim->status().state == 0);
    out << "T05 PASS" << Qt::endl;
    f.connectBoard();
    auto n = f.sent(0x22), configs = f.sent(0x21);
    f.sim->delayNext(0x21, 800);
    w.start->click();
    until([&] { return f.sent(0x21) > configs; });
    w.stop->click();
    f.wait(S::ConnectedIdle);
    VERIFY(f.sent(0x22) == n);
    f.sim->dropNext(0x22);
    w.start->click();
    f.wait(S::ConnectedIdle);
    VERIFY(f.sent(0x22) == n + 1 && f.sim->status().state == 0);
    out << "T06 PASS" << Qt::endl;
    f.sim->setStatus({2, 0, false, 71, {}}); // idle probe must not allow another start
    f.wait(S::Uncertain);
    VERIFY(!w.start->isEnabled());
    w.stop->click();
    f.wait(S::ConnectedIdle);
    w.start->click();
    f.wait(S::Running);
    f.sim->offline = true;
    w.close();
    f.wait(S::Uncertain);
    VERIFY(!w.port->isEnabled() && !w.link->isEnabled() && w.alert->isVisible());
    QTimer::singleShot(20, [] {
        if (auto b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
            b->accept();
    });
    VERIFY(!w.close() && w.isVisible());
    f.sim->offline = false;
    w.stop->click();
    f.wait(S::Disconnected);
    {
        Fixture direct(fresh());
        direct.w.motor->total->clear();
        direct.w.stop->click();
        direct.wait(S::Disconnected);
        VERIFY(direct.sent(0x20) == 0 && direct.sent(0x23) == 1 && !direct.sim->isOpen());
    }
    out << "T07 PASS" << Qt::endl;
    f.connectBoard();
    w.start->click();
    f.wait(S::Running);
    s = f.sim->status();
    s.counts = {11, 22, 33, 44, 55, 66, 77, 88};
    f.sim->setStatus(s);
    until([&] { return count(5) == "88"; });
    for (int r = 0; r < 6; r++)
        VERIFY(count(r) == QString::number(s.counts[visible[r]]));
    ++s.runId;
    s.counts.fill(999);
    f.sim->setStatus(s);
    f.wait(S::ConnectedIdle);
    VERIFY(count(5) == "88");
    f.sim->offline = true;
    f.wait(S::Disconnected);
    VERIFY(w.findChild<QLabel *>("lblStatusFreshness")->text().contains("已过期"));
    out << "T08 PASS" << Qt::endl;
    for (auto text : {"", "  ", "xx", "-1", "4294967296"})
    {
        w.motor->total->setText(text);
        w.offline->click();
        VERIFY(w.motor->error->text().contains("STEP 总数") && ConfigStore::load(path).motor.totalSteps == 5);
    }
    w.motor->total->setText("5");
    t->fields[0][2]->setText("0.019");
    VERIFY(w.motor->error->text().contains("0.02"));
    t->fields[0][2]->setText("0.02");
    VERIFY(w.motor->error->isHidden());
    out << "T09 PASS" << Qt::endl;
    w.resize(1060, 660);
    for (int i = 0; i < 3; i++)
    {
        w.tabs->setCurrentIndex(i);
        pump();
        VERIFY(w.size() == QSize(1060, 660) && w.stop->visibleRegion().boundingRect() == w.stop->rect());
    }
    VERIFY(w.tabs->count() == 3 && table->rowCount() == 6 && t->rowCount() == 6 && t->columnCount() == 6);
    VERIFY(!w.findChild<QComboBox *>() && w.log->maximumBlockCount() == 500 && w.log->isReadOnly());
    for (auto b : w.findChildren<QPushButton *>())
        VERIFY(!QStringList({"测试 10 步", "保存参数", "急停 FPGA"}).contains(b->text()));
    VERIFY(formatAppWindowTitle(QStringLiteral("1.0.0"), QStringLiteral("abcdef1234567"), false) ==
           QStringLiteral("PAEIICM v1.0.0 (abcdef1) · 光声内窥控制模块"));
    VERIFY(formatAppWindowTitle(QStringLiteral("1.0.0"), QStringLiteral("abcdef1234567"), true) ==
           QStringLiteral("PAEIICM v1.0.0 (abcdef1-dirty) · 光声内窥控制模块"));
    VERIFY(formatAppWindowTitle(QStringLiteral("1.0.0"), QString(), false) ==
           QStringLiteral("PAEIICM v1.0.0 (unknown) · 光声内窥控制模块"));
    VERIFY(w.windowTitle().startsWith(QStringLiteral("PAEIICM v") + QStringLiteral(PAEIICM_VERSION_STRING)));
    out << "T10 PASS" << Qt::endl;
}
} // namespace
int uiTest(QString path, QString log, QString prefix)
{
    QFile file(log);
    if (!log.isEmpty() && !file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return 2;
    QString buffer;
    QTextStream out(&buffer);
    try
    {
        if (prefix.isEmpty())
            tests(path, out);
        else
            shots(path, prefix);
    }
    catch (const std::exception &e)
    {
        out << "FAIL " << e.what() << Qt::endl;
        if (file.isOpen())
            file.write(buffer.toUtf8());
        return 1;
    }
    if (file.isOpen())
        file.write(buffer.toUtf8());
    return 0;
}
