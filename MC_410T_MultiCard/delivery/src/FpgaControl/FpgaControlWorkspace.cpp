#include "FpgaControl/FpgaControlWorkspace.h"
#include <QDir>
#include <QFormLayout>
#include <QFile>
#include <QDateTime>
#include <QHeaderView>
#include <QMessageBox>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>
using namespace paf8;
using S = ControllerState;
using I = StopIntent;
namespace
{
// Serialize only the wire START with the synchronous host submission.
// The controller releases its snapshot mutex around transport I/O.
class SubmissionTransport final : public SerialTransport {
    std::shared_ptr<SerialTransport> io;
    std::mutex &gate;
public:
    SubmissionTransport(std::shared_ptr<SerialTransport> value, std::mutex &lock) : io(value), gate(lock) {}
    void open(const std::string &port) override { io->open(port); }
    void close() override { io->close(); }
    Bytes exchange(const Bytes &frame, const std::atomic<bool> &cancel) override {
        if (frame.at(1) == 0x21 || frame.at(1) == 0x22) {
            std::lock_guard<std::mutex> wait(gate);
        }
        return io->exchange(frame,cancel);
    }
};
template <class T> T *named(T *w, const char *name)
{
    w->setObjectName(name);
    return w;
}
QPushButton *button(const char *name, const char *text, const char *kind = "secondary")
{
    auto b = named(new QPushButton(text), name);
    b->setProperty("kind", kind);
    return b;
}
} // namespace
FpgaControlWorkspace::FpgaControlWorkspace(QString configPath, std::shared_ptr<SerialTransport> io, bool fast, PortEnumerator enumerate)
    : bridge(std::make_shared<SubmissionTransport>(io,startGate), fast), fastMode_(fast), path(configPath)
{
    setObjectName("fpgaLeftPanel");
    setFixedWidth(320);
    setStyleSheet("QGroupBox{padding:5px;margin-top:12px;} QPushButton{padding:4px;} "
                  "QPushButton#btnStart:enabled,QPushButton[connState=connected]{background:#009999;color:white;}"
                  "QPushButton#btnStop:enabled{background:#D13438;color:white;}"
                  "QPlainTextEdit{background:#1E1E1E;color:#ddd;} QLabel#lblRunAlert,QLabel#lblFormError{color:#FF7B72;}");
    ControlConfig c = ControlConfig::makeDefault();
    QString loadError;
    try
    {
        const auto local = qEnvironmentVariable("LOCALAPPDATA");
        if (!QFile::exists(path) && !local.isEmpty()) {
            for (auto folder : {"PAEIICM", "PAimage_FPGA_Minimal"}) {
                const auto seed = QDir(local).filePath(QString(folder) + "/config.json");
                if (!QFile::exists(seed)) continue;
                if (!QFile::copy(seed, path)) {
                    migration.backupFailed = true;
                    throw std::runtime_error("无法复制控制配置种子");
                }
                break;
            }
        }
        c = ConfigStore::load(path, &migration);
        dirty = migration.requiresConfirm;
    }
    catch (const std::exception &e)
    {
        loadError = e.what();
        dirty = true;
    }
    auto stack = new QVBoxLayout(this);
    stack->setContentsMargins(6, 6, 6, 6);
    stack->setSpacing(5);
    auto group = [&](QString title) {
        auto g = new QGroupBox(title);
        stack->addWidget(g);
        auto layout = new QVBoxLayout(g);
        layout->setSpacing(4);
        return layout;
    };
    auto conn = group("连接");
    auto row = new QHBoxLayout;
    conn->addLayout(row);
    row->addWidget(new QLabel("串口"));
    portCombo = new PortComboBox(std::move(enumerate));
    port = portCombo->lineEdit();
    port->setText(QString::fromStdString(c.port));
    row->addWidget(portCombo, 1);
    link = button("btnConnect", "未连接");
    link->setFixedWidth(88);
    row->addWidget(link);
    savedConfig = c;
    savedConfig.port = normalizeComPort(c.port);
    canSaveBuzzer = !savedConfig.port.empty() && loadError.isEmpty() && !migration.requiresConfirm && !migration.backupFailed;
    buzzer = named(new QCheckBox("蜂鸣器仅故障/急停报警"), "checkBuzzerAlertOnly");
    buzzer->setChecked(c.buzzerAlertOnly);
    buzzer->setToolTip("运行中停止、断开、关窗、保护停机及板端故障或拒帧仍会鸣响");
    conn->addWidget(buzzer);
    bridge.controller.setBuzzerAlertOnly(c.buzzerAlertOnly);
    connect(buzzer, &QCheckBox::toggled, this, [this](bool value) {
        bridge.controller.setBuzzerAlertOnly(value);
        // Persist only against the last saved form. Pending edits may be invalid.
        if (!canSaveBuzzer)
        {
            record("蜂鸣器设置将在离线检查保存参数时写入");
            return;
        }
        savedConfig.buzzerAlertOnly = value;
        try
        {
            ConfigStore::save(path, savedConfig);
        }
        catch (const std::exception &e)
        {
            dirty = true;
            parameters();
            record("蜂鸣器设置保存失败：" + QString::fromUtf8(e.what()));
        }
    });
    auto run = group("运行");
    auto actions = new QHBoxLayout;
    run->addLayout(actions);
    start = button("btnStart", "开始运行", "run");
    stop = button("btnStop", "停止运行", "stop");
    offline = button("btnOfflineCheck", "离线检查");
    for (auto b : {start, stop, offline})
    {
        actions->addWidget(b);
        b->setMinimumHeight(38);
    }
    alert = named(new QLabel, "lblRunAlert");
    alert->setWordWrap(true);
    run->addWidget(alert);
    reset = button("btnReset", "设备已断电或停止 · 解除锁定");
    run->addWidget(reset);
    param = named(new QLabel, "lblParamState");
    run->addWidget(param);
    auto changed = [this] {
        dirty = true;
        evaluate();
    };
    auto edited = [this] { scheduleEvaluate(); };
    evalDebounce_.setSingleShot(true);
    evalDebounce_.setTimerType(Qt::PreciseTimer);
    connect(&evalDebounce_, &QTimer::timeout, this, [this] { evaluate(); });
    deviceDebounce_.setSingleShot(true);
    deviceDebounce_.setTimerType(Qt::PreciseTimer);
    deviceDebounce_.setInterval(250);
    connect(&deviceDebounce_, &QTimer::timeout, this, [this] {
        for (auto &message : portCombo->refreshPortsWithLog())
            record(message);
    });
    auto scroll = paramScroll_ = named(new QScrollArea, "paramScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    motor = new MotorParamPanel(c.motor, edited, changed);
    static_cast<QFormLayout*>(motor->layout())->setRowWrapPolicy(QFormLayout::WrapLongRows);
    motor->total->setMinimumWidth(72);
    motor->steps->setMinimumWidth(72);
    auto settings = new QWidget;
    auto form = new QVBoxLayout(settings);
    form->setContentsMargins(0, 0, 0, 0);
    outputs = new QGroupBox("输出开关与预热");
    auto grid = new QGridLayout(outputs);
    grid->setHorizontalSpacing(4);
    auto add = [&](const char *name, QString text, bool checked, int r, int col, int span = 1) {
        auto check = named(new QCheckBox(text), name);
        check->setChecked(checked);
        grid->addWidget(check, r, col, 1, span);
        connect(check, &QCheckBox::toggled, this, changed);
        return check;
    };
    auto sw = c.switches;
    motorOn = add("checkMotor", "电机开关（电机 1 · J3-17）", sw.motor, 0, 0, 3);
    laser = add("checkLaser", "激光器开关", sw.laser, 1, 0);
    laser1 = add("checkLaser1", "Laser 1", sw.laser1, 1, 1);
    laser2 = add("checkLaser2", "Laser 2", sw.laser2, 1, 2);
    daq = add("checkDaq", "DAQ 开关（J3-21）", sw.daq, 2, 0, 3);
    warmup = add("checkWarmup", "激光器预热", c.warmup.enabled, 3, 0);
    lastSeconds = c.warmup.seconds;
    seconds = named(new QLineEdit(QString::number(lastSeconds, 'g', QLocale::FloatingPointShortest)), "editWarmupSeconds");
    seconds->setMaximumWidth(76);
    seconds->setAccessibleName("预热时间 (s)");
    grid->addWidget(seconds, 3, 1);
    grid->addWidget(new QLabel("s"), 3, 2);
    connect(seconds, &QLineEdit::textChanged, this, edited);
    form->addWidget(outputs);
    form->addWidget(motor);
    form->addStretch();
    scroll->setWidget(settings);
    scroll->setMinimumHeight(110);
    stack->addWidget(scroll, 6);
    log = named(new QPlainTextEdit, "fpgaLogView");
    log->setReadOnly(true);
    log->setMaximumBlockCount(500);
    log->setFixedHeight(100);
    stack->addWidget(new QLabel("事件日志"));
    stack->addWidget(log, 1);
    side = named(new QWidget(this), "fpgaSidePanel");
    side->setMinimumWidth(360);
    auto right = new QVBoxLayout(side);
    right->setContentsMargins(4,4,4,4);
    right->setSizeConstraint(QLayout::SetNoConstraint);
    tabs = named(new QTabWidget, "displayTabs");
    tabs->setStyleSheet("QTabBar::tab {min-width:76px;padding:7px 10px;}");
    right->addWidget(tabs, 1);
    auto page = new QWidget;
    auto v = new QVBoxLayout(page);
    v->setContentsMargins(12, 14, 12, 14);
    v->setSpacing(14);
    table = new ChannelTable(c, edited, changed);
    v->addWidget(table, 1);
    table->verticalHeader()->setMinimumSectionSize(41);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto hint = new QLabel("Q 延迟相对于同组外触发首沿。频率不同时，仅首沿按设定偏移，后续各自计时。");
    hint->setWordWrap(true);
    v->addWidget(hint);
    tabs->addTab(page, "输出通道");
    chart = new TimingChart;
    tabs->addTab(chart, "时序预览");
    status = new RunStatusPage;
    tabs->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Expanding);
    table->setDarkTheme(true);
    chart->setDarkTheme(true);
    status->setDarkTheme(true);
    observation = named(new QLabel("采集端未关联测量"), "fpgaObservation");
    observation->setWordWrap(true);
    status->layout()->addWidget(observation);
    tabs->addTab(status, "运行状态");
    box = named(new QLabel, "statusBox");
    box->setWordWrap(true);
    right->addWidget(box);
    auto info = new QHBoxLayout;
    run->addLayout(info);
    auto bar = [&](const char *name) {
        auto label = named(new QLabel, name);
        info->addWidget(label);
        return label;
    };
    linkState = bar("linkState");
    fpgaState = bar("fpgaState");

    connect(port, &QLineEdit::textChanged, this, &FpgaControlWorkspace::onPortEdited);
    connect(offline, &QPushButton::clicked, this, [this] { evaluate(true); });
    connect(start, &QPushButton::clicked, this, [this] { evaluate(true, true); });
    connect(link, &QPushButton::clicked, this, [this] {
        if (beforeCommand) beforeCommand();
        if (bridge.controller.snapshot().state == S::Disconnected)
        {
            const auto name = resolvedPort();
            if (name.empty() || !bridge.controller.connectAsync(name))
                record("请输入有效串口名（如 COM7）");
        }
        else
            bridge.controller.stopRun(I::DisconnectAfter);
        refresh();
    });
    connect(stop, &QPushButton::clicked, this, [this] {
        if (beforeCommand) beforeCommand();
        bool direct = bridge.controller.snapshot().state == S::Disconnected;
        const auto name = resolvedPort();
        if ((direct && name.empty()) || !bridge.controller.stopRun(direct ? I::DirectUnconnected : I::KeepConnected, name))
            record("请输入串口，未发送 STOP");
        refresh();
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        if (QMessageBox::warning(this, "停止未确认", "仅在原串口永久消失且设备已断电或停止时解除。继续？",
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes &&
            QMessageBox::question(this, "再次确认", "已亲自确认原设备已断电或物理停止？",
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        {
            bridge.controller.resetConfirmed();
            refresh();
        }
    });
    connect(&bridge.timer, &QTimer::timeout, this, &FpgaControlWorkspace::refresh);
    bridge.timer.start();
    evaluate();
    refresh();
    if (migration.requiresConfirm)
        record(migration.warning);
    record(loadError.isEmpty() ? "参数已载入，可先离线检查" : "配置读取失败，已使用默认值：" + loadError);
}
void FpgaControlWorkspace::record(QString msg)
{
    log->appendPlainText(QTime::currentTime().toString("HH:mm:ss  ") + msg);
}
void FpgaControlWorkspace::parameters()
{
    QString state = locked ? "已锁定" : dirty ? "已修改" : "已保存";
    param->setText("参数  ·  " + state);

}
std::string FpgaControlWorkspace::resolvedPort() const
{
    if (lastSnapshot_.state != S::Disconnected)
        return lastSnapshot_.port;
    return normalizeComPort(port->text().trimmed().toStdString());
}

void FpgaControlWorkspace::onPortEdited()
{
    dirty = true;
    portError_ = resolvedPort().empty() ? "请输入有效串口名（如 COM7）" : "";
    renderFormErrors(false);
    parameters();
}

void FpgaControlWorkspace::renderFormErrors(bool save)
{
    QStringList errors;
    for (auto &error : {portError_, timingError_})
        if (!error.isEmpty())
            errors << error;
    auto text = errors.join("；");
    motor->error->setText(text);
    motor->error->setVisible(!text.isEmpty());
    box->setText(text.isEmpty() ? previewText_ :
        (migration.requiresConfirm ? migration.warning + "\n" : QString()) + "请检查输入  ·  " + text);
    if (save && !text.isEmpty())
    {
        record(text);
        if (motor->error->isVisible())
        {
            motor->layout()->activate();
            paramScroll_->widget()->layout()->activate();
            paramScroll_->ensureWidgetVisible(motor->error, 8, 12);
        }
    }
}

void FpgaControlWorkspace::scheduleEvaluate()
{
    dirty = true;
    parameters();
    if (fastMode_)
        evaluate();
    else
    {
        table->updateTooltips(motor->steps->text().toUInt());
        evalDebounce_.start(100);
    }
}

void FpgaControlWorkspace::evaluate(bool save, bool run)
{
    evalDebounce_.stop();
    portError_ = resolvedPort().empty() ? "请输入有效串口名（如 COM7）" : "";
    if (save)
        table->commitPendingEdit();
    ControlConfig c = ControlConfig::makeDefault();
    c.buzzerAlertOnly = buzzer->isChecked();
    c.switches = {motorOn->isChecked(), laser->isChecked(), laser1->isChecked(), laser2->isChecked(), daq->isChecked()};
    motor->direction->setEnabled(c.switches.motor);
    laser1->setEnabled(c.switches.laser);
    laser2->setEnabled(c.switches.laser);
    warmup->setEnabled(c.waitsForLaser());
    bool waiting = c.waitsForLaser() && warmup->isChecked();
    seconds->setEnabled(waiting);
    c.motor.stepsPerCycle = motor->steps->text().toUInt();
    table->mirror(c);
    try
    {
        if (waiting)
        {
            auto w = number(seconds->text(), "预热时间");
            if (w <= 0 || w > 3600)
                throw std::runtime_error("预热时间须大于 0 且不超过 3600 s");
            lastSeconds = w;
        }
        c.warmup = {warmup->isChecked(), lastSeconds};
        c.motor = motor->read();
        c.port = resolvedPort();
        table->read(c);
        auto id = run ? QRandomGenerator::global()->generate() : 1u;
        auto p = Paf8Protocol::compile(c, id ? id : 1);
        timingError_.clear();
        lastValidPlan_ = p;
        chart->setPlan(lastValidPlan_);
        auto n = c.motor.totalSteps;
        QStringList active;
        if (p.hasMotor)
            active << "电机 1";
        if (c.channelActive(4))
            active << "激光 1";
        if (c.channelActive(6))
            active << "激光 2";
        if (p.hasDaq)
            active << "DAQ";
        QString output = "实际输出：" + active.join(" + ");
        QString summary = output + (n ? QString("\n全局周期 G = %1").arg(p.groups) : "\n连续无限运行（手动停止）");
        if (n && p.hasMotor)
            summary += QString("  ·  末组 %1 STEP").arg((n - 1) % p.groupSize + 1);
        if (p.hasMotor)
            summary += QString("\n组内 STEP  %1 Hz").arg(double(kClockHz) / p.pulses[0].period, 0, 'g', 8);
        if (p.warmupBoundaryTicks)
        {
            auto sec = [](uint64_t ticks) { return QString::number(double(ticks) / kClockHz, 'f', 3); };
            auto wait = p.warmupBoundaryTicks - p.laserRefTick;
            bool aligned = wait > p.warmupRequestedTicks;
            if (!p.laserRefTick && !aligned)
                summary += "\n预热等待 B = " + sec(wait) + " s（自首路激光外触发 CLK 起算）";
            else
                summary += QString("\n首 CLK %1 s · 实际等待 %2 s · 正式窗口起点 B = %3 s")
                    .arg(sec(p.laserRefTick), sec(wait), sec(p.warmupBoundaryTicks));
            if (aligned)
                summary += "（输入 " + seconds->text().trimmed() + " s，按基准周期向上对齐）";
            if (p.pulses[3].period && p.pulses[5].period && p.pulses[3].delay != p.pulses[5].delay)
                summary += "\n双激光首 CLK 存在偏置，以上等待以最早一路起算，较晚一路至 B 的等待略短。";
        }
        if (n)
            summary += QString("\n扫描 %1 s  ·  总计 %2 s")
                           .arg(double(p.sequenceEnd - p.warmupBoundaryTicks) / kClockHz, 0, 'f', 3)
                           .arg(double(p.sequenceEnd) / kClockHz, 0, 'f', 3);
        if (p.warmupBoundaryTicks)
            summary += "\n定时到达不代表实测光强已稳定。";
        if (p.asyncRates)
            summary += "\n异步频率模式，仅按基准周期对齐边界 B，后续周期不锁相。";
        motor->summary->setText(summary);
        previewText_ = migration.requiresConfirm ? migration.warning :
                     output + QString("    |    基准周期 %1 μs").arg(p.baseCycleTicks / 50., 0, 'g', 9) +
                     (p.asyncRates ? "    |    异步频率" : "");
        renderFormErrors(save);
        if (save && portError_.isEmpty() && timingError_.isEmpty())
        {
            if (migration.backupFailed || (run && migration.requiresConfirm))
            {
                record(migration.backupFailed ? "备份失败，已阻止保存与启动" : migration.warning);
                return;
            }
            try
            {
                ConfigStore::save(path, c);
                savedConfig = c;
                canSaveBuzzer = true;
                if (migration.requiresConfirm)
                {
                    migration = {};
                    evaluate();
                }
            }
            catch (const std::exception &e)
            {
                dirty = true;
                record((run ? "保存失败，已阻止启动：" : "保存失败：") + QString::fromUtf8(e.what()));
                parameters();
                return;
            }
            dirty = false;
            revision = UINT64_MAX;
            record(run ? "参数已保存，准备下发" : "离线检查通过，参数已保存");
            if (beforeCommand) beforeCommand();
            const auto snapshot = bridge.controller.snapshot();
            if (snapshot.state == S::ConnectedIdle && snapshot.verified) {
                std::lock_guard<std::mutex> guard(startGate);
                if (run && !bridge.controller.startRun(p))
                    box->setText(QString::fromStdString(bridge.controller.snapshot().message));
                else if (submitted)
                    submitted(p,c,run);
            }
            refresh();
        }
    }
    catch (const std::exception &e)
    {
        timingError_ = QString::fromUtf8(e.what());
        motor->summary->clear();
        chart->setPlan(std::nullopt);
        renderFormErrors(save);
    }
    parameters();
}
void FpgaControlWorkspace::refresh()
{
    if (revision == bridge.controller.currentRevision())
    {
        if (lastSnapshot_.state == S::Running && !lastSnapshot_.takeover &&
            (!phaseThrottle_.isValid() || phaseThrottle_.elapsed() >= 100))
        {
            phaseThrottle_.restart();
            status->refreshPhase(lastSnapshot_);
        }
        return;
    }
    auto s = bridge.controller.snapshot();
    lastSnapshot_ = s;
    revision = s.revision;
    auto st = s.state;
    bool d = st == S::Disconnected, handshake = st == S::Connecting, idle = st == S::ConnectedIdle,
         uncertain = st == S::Uncertain;
    locked = !d && !idle;
    portCombo->setEnabled(d);
    motor->setEnabled(!locked);
    table->setEnabled(!locked);
    outputs->setEnabled(!locked);
    buzzer->setEnabled(d || idle || st == S::Running);
    if (buzzerRevision != s.buzzerRevision)
    {
        buzzerRevision = s.buzzerRevision;
        record(QString::fromStdString(s.buzzerMessage));
    }
    auto green = s.verified && !uncertain;
    link->setProperty("connState", handshake ? "connecting" : green ? "connected" : "disconnected");
    link->setText(handshake ? "连接中" : green ? "已连接" : "未连接");
    link->setEnabled(d || idle || st == S::Running || st == S::Starting);
    link->style()->unpolish(link);
    link->style()->polish(link);
    start->setEnabled(idle && !migration.requiresConfirm && !migration.backupFailed);
    offline->setEnabled(!locked);
    stop->setEnabled(st != S::Stopping);
    reset->setVisible(uncertain);
    alert->setVisible(uncertain || s.takeover);
    alert->setText(uncertain ? "停止未确认：请恢复原串口并点击停止运行" : "已接管板端运行，请核对目标设备");
    static const QStringList states = {"未连接", "握手中", "空闲", "启动中", "运行中", "停止中", "停止未确认"};
    linkState->setText(link->text() + "  " + QString::fromStdString(s.port));
    fpgaState->setText("FPGA  ·  " + states.at(int(st)));
    parameters();
    status->refresh(s);
    if (lastMessage != s.message)
    {
        lastMessage = s.message;
        record(QString::fromStdString(s.message));
    }
}
