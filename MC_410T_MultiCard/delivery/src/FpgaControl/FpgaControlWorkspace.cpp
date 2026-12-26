#include "CapsuleSwitchStyle.h"
#include "FpgaControl/FpgaControlWorkspace.h"
#include <QDir>
#include <QPainter>
#include <QSettings>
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
    void beforeStart() override { std::lock_guard<std::mutex> wait(gate); }
    void open(const std::string &port) override { io->open(port); }
    void close() override { io->close(); }
    Bytes exchange(const Bytes &frame, const std::atomic<bool> &cancel) override {
        if (frame.at(1) == 0x21) {
            std::lock_guard<std::mutex> wait(gate);
        }
        return io->exchange(frame,cancel);
    }
};
class OutputSwitch final : public QAbstractButton
{
public:
    enum Kind { Main, Master, Child, Warmup };
    OutputSwitch(QString title, Kind kind, QString pin = {}, QAbstractButton *master = nullptr)
        : kind_(kind), pin_(pin), master_(master)
    {
        setText(title);
        setAccessibleName(title + " " + pin);
        setCheckable(true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(kind == Main ? 43 : 30);
    }
private:
    Kind kind_;
    QString pin_;
    QAbstractButton *master_;
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool available = !master_ || master_->isChecked();
        const bool on = available && isChecked();
        const bool child = kind_ == Child;
        const bool main = kind_ == Main;
        const bool heat = kind_ == Warmup;
        if (main || child) {
            p.setBrush(QColor(!available ? "#1B1F27" : child ? (on ? "#D6E0DD" : "#2A313B")
                                                           : (on ? "#BDC6D4" : "#232731")));
        }
        p.setPen(hasFocus() ? QPen(QColor("#FFFFFF"), 1.5) :
                 QPen(QColor(255,255,255, main || child ? (on ? 90 : 16) : 0)));
        p.drawRoundedRect(QRectF(rect()).adjusted(.8,.8,-.8,-.8), 8, 8);
        const bool noTarget = heat && parentWidget() && parentWidget()->property("level").toInt() == 3;
        if (!isEnabled() && !noTarget) p.setOpacity(available ? .72 : .45);
        const int mid = height()/2;
        const bool master = kind_ == Master;
        const int trackWidth = master ? 34 : 28;
        const int x = heat ? 5 : width()-trackWidth-(master ? 2 : 9);
        p.save();
        if (noTarget) p.setOpacity(0.55);
        CapsuleSwitchStyle::drawTrack(p, QRectF(x,mid-(master ? 9.5 : 8),trackWidth,master ? 19 : 16),
                                      isChecked(), !heat);
        p.restore();
        QFont face = font();
        face.setPixelSize(main ? 13 : 12);
        face.setBold(true);
        p.setFont(face);
        p.setPen(QColor(noTarget ? "#D5DEDC" : !on ? "#A6B0BF" : main ? "#151921" : master ? "#131D1B" : "#141C1A"));
        const int left = heat ? 39 : master ? 2 : 9;
        p.drawText(QRect(left,0,width()-left,main ? 26 : height()), Qt::AlignVCenter,text());
        if (main) {
            p.setFont(QFont("Consolas"));
            face = p.font();
            face.setPixelSize(10);
            p.setFont(face);
            p.setPen(QColor(on ? "#4A5466" : "#8992A3"));
            p.drawText(QRect(left,22,width()-left,16),Qt::AlignVCenter,pin_);
        }
    }
};

class WarmupRow final : public QFrame
{
public:
    WarmupRow(QAbstractButton *button, QLineEdit *editor) : warmup(button), seconds(editor) {}
private:
    QAbstractButton *warmup;
    QLineEdit *seconds;
    bool armed = false;

    bool allowed(QMouseEvent *event) const
    {
        const QPoint pos = event->position().toPoint();
        return event->button()==Qt::LeftButton && warmup->isEnabled() && rect().contains(pos)
            && !warmup->geometry().contains(pos) && !seconds->geometry().contains(pos);
    }
    void mousePressEvent(QMouseEvent *event) override { armed = allowed(event); }
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        const bool activate = armed && allowed(event);
        armed = false;
        if (activate && warmup->isEnabled()) warmup->click();
    }
    void changeEvent(QEvent *event) override
    {
        if (event->type()==QEvent::EnabledChange) armed = false;
        QFrame::changeEvent(event);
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
FpgaControlWorkspace::FpgaControlWorkspace(QString configPath, std::shared_ptr<SerialTransport> io, bool fast, PortEnumerator enumerate, QString iniPath)
    : bridge(std::make_shared<SubmissionTransport>(io,startGate), fast), fastMode_(fast), path(configPath), iniPath_(iniPath)
{
    setObjectName("fpgaLeftPanel");
    setFixedWidth(256);
    setStyleSheet("QLabel#lblRunAlert,QLabel#lblFormError{color:#FF7B72;}");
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
    for (int g : ChannelTable::kIntegratedRowChannels)
        activeLowByChannel_[g] = c.channels[g].activeLow;
    const QStringList startupWarnings = migration.preserveJsonPolarity ? QStringList{} : reloadActiveLowFromIni(c);
    applyActiveLow(c);
    auto stack = new QVBoxLayout(this);
    stack->setContentsMargins(0, 6, 0, 0);
    stack->setSpacing(5);
    auto topBox = new QVBoxLayout;
    topBox->setContentsMargins(6, 0, 6, 0);
    topBox->setSpacing(5);
    stack->addLayout(topBox);
    auto group = [](QVBoxLayout *target, QString title) {
        auto g = new QGroupBox(title);
        g->setProperty("graphiteCard", true);
        target->addWidget(g);
        auto layout = new QVBoxLayout(g);
        layout->setSpacing(4);
        return layout;
    };
    auto conn = group(topBox, "连接");
    auto row = new QHBoxLayout;
    conn->addLayout(row);
    conn->parentWidget()->setObjectName("grpFpgaConnect");
    conn->parentWidget()->setFixedHeight(70);
    row->setSpacing(6);
    portCombo = new PortComboBox(std::move(enumerate));
    port = portCombo->lineEdit();
    port->setText(QString::fromStdString(c.port));
    row->addWidget(portCombo, 1);
    link = button("btnConnect", "未连接");
    link->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    portCombo->setFixedHeight(30);
    link->setFixedSize(92,30);
    row->addWidget(link);
    savedConfig = c;
    savedConfig.port = normalizeComPort(c.port);
    canSaveBuzzer = !savedConfig.port.empty() && loadError.isEmpty() && !migration.requiresConfirm && !migration.backupFailed;
    buzzer = named(new QCheckBox("蜂鸣器仅故障/急停报警"), "checkBuzzerAlertOnly");
    CapsuleSwitchStyle::install(buzzer);
    buzzer->setChecked(c.buzzerAlertOnly);
    buzzer->setToolTip("运行中停止、断开、关窗、保护停机及板端故障或拒帧仍会鸣响");
    bridge.controller.setBuzzerAlertOnly(c.buzzerAlertOnly);
    connect(buzzer, &QCheckBox::toggled, this, [this](bool value) {
        bridge.controller.setBuzzerAlertOnly(value);
        // Persist only against the last saved form. Pending edits may be invalid.
        if (!canSaveBuzzer)
        {
            record("蜂鸣器设置将在离线检查保存参数时写入");
            return;
        }
        applyActiveLow(savedConfig);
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
    auto run = group(topBox, "运行");
    auto actions = new QHBoxLayout;
    run->addLayout(actions);
    start = button("btnStart", "开始运行", "run");
    stop = button("btnStop", "停止运行", "stop");
    stop->setProperty("runActive", false);
    offline = button("btnOfflineCheck", "离线检查");
    actions->setSpacing(6);
    actions->addWidget(start,1);
    actions->addWidget(offline,1);
    run->addWidget(stop);
    for (auto b : {start, stop, offline}) b->setMinimumHeight(34);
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
    class ParameterScrollArea final : public QScrollArea {
        bool viewportEvent(QEvent *event) override {
            if (event->type() == QEvent::Resize && widget()) {
                const int spare = qBound(0, viewport()->width() - 244, 12);
                widget()->layout()->setContentsMargins(spare / 2, 0, spare - spare / 2, 6);
                // Apply the new margins before the next paint when the scrollbar disappears.
                widget()->layout()->activate();
            }
            return QScrollArea::viewportEvent(event);
        }
    };
    auto scroll = paramScroll_ = named(new ParameterScrollArea, "paramScroll");
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    motor = new MotorParamPanel(c.motor, edited, changed, {true,false,true});
    static_cast<QFormLayout*>(motor->layout())->setRowWrapPolicy(QFormLayout::WrapLongRows);
    auto formMotor = static_cast<QFormLayout*>(motor->layout());
    int directionRow;
    QFormLayout::ItemRole role;
    formMotor->getWidgetPosition(motor->direction,&directionRow,&role);
    returnMotor_ = new QPushButton("复位本轮");
    returnMotor_->setObjectName("returnMotor");
    returnMotor_->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    returnMotor_->setEnabled(false);
    auto returnRow = named(new QWidget, "returnRow");
    auto returnLayout = new QHBoxLayout(returnRow);
    returnLayout->setContentsMargins(0,0,0,0);
    returnLayout->setSpacing(6);
    autoReturn_ = named(new QCheckBox("自动复位"), "checkAutoReturn");
    autoReturn_->setAccessibleName("自动复位");
    CapsuleSwitchStyle::install(autoReturn_);
    autoReturn_->setFixedHeight(30);
    returnMotor_->setFixedHeight(30);
    returnLayout->addWidget(autoReturn_);
    returnLayout->addWidget(returnMotor_,1);
    formMotor->insertRow(directionRow+1,returnRow);
    connect(autoReturn_, &QCheckBox::toggled, this, &FpgaControlWorkspace::updateReturnControls);
    connect(returnMotor_,&QPushButton::clicked,this,[this] {
        if (cancelReturn) cancelReturn("手动复位");
        if (beforeCommand) beforeCommand();
        bridge.controller.returnMotor();
        refresh();
    });
    motor->total->setMinimumWidth(72);
    motor->steps->setMinimumWidth(72);
    auto settings = new QWidget;
    auto form = new QVBoxLayout(settings);
    form->setContentsMargins(6, 0, 6, 6);
    motor->setProperty("graphiteCard", true);
    outputs = new QGroupBox("输出开关与预热");
    outputs->setProperty("graphiteCard", true);
    auto grid = new QGridLayout(outputs);
    grid->setContentsMargins(6,6,6,6);
    grid->setSpacing(6);
    grid->setColumnStretch(0,1);
    grid->setColumnStretch(1,1);
    using Switch = OutputSwitch;
    auto add = [&](const char *name, Switch *control, bool checked) {
        named(control,name);
        control->setChecked(checked);
        connect(control,&QAbstractButton::toggled,this,changed);
        return control;
    };
    const auto sw = c.switches;
    daq = add("checkDaq",new Switch("DAQ",Switch::Main,"J3-21"),sw.daq);
    motorOn = add("checkMotor",new Switch("Motor1",Switch::Main,"J3-17"),sw.motor);
    grid->addWidget(daq,0,0);
    grid->addWidget(motorOn,0,1);
    auto lasers = named(new QFrame, "LaserMasterPlate");
    grid->addWidget(lasers,1,0,1,2);
    auto pair = new QGridLayout(lasers);
    pair->setContentsMargins(7,2,7,7);
    pair->setSpacing(5);
    pair->setColumnStretch(0,1);
    pair->setColumnStretch(1,1);
    laser = add("checkLaser",new Switch("激光器总控",Switch::Master),sw.laser);
    laser1 = add("checkLaser1",new Switch("Laser 1",Switch::Child,{},laser),sw.laser1);
    laser2 = add("checkLaser2",new Switch("Laser 2",Switch::Child,{},laser),sw.laser2);
    pair->addWidget(laser,0,0,1,2);
    pair->addWidget(laser1,1,0);
    pair->addWidget(laser2,1,1);
    warmup = add("checkWarmup",new Switch("激光预热",Switch::Warmup,{},laser),c.warmup.enabled);
    lastSeconds = c.warmup.seconds;
    seconds = named(warmupEditor(lastSeconds), "editWarmupSeconds");
    seconds->setFixedSize(56,24);
    seconds->setAlignment(Qt::AlignCenter);
    seconds->setAccessibleName("预热时间 (s)");
    auto heat = named(new WarmupRow(warmup,seconds),"warmupRow");
    auto heatRow = new QHBoxLayout(heat);
    heatRow->setContentsMargins(2,1,6,1);
    heatRow->setSpacing(4);
    pair->addWidget(heat,2,0,1,2);
    heatRow->addWidget(warmup,1);
    heatRow->addWidget(seconds);
    auto unit = named(new QLabel("s"),"warmupUnit");
    unit->setAttribute(Qt::WA_TransparentForMouseEvents);
    heatRow->addWidget(unit);
    syncOutputStyle();
    connect(seconds, &QLineEdit::textChanged, this, edited);
    form->addWidget(outputs);
    form->addWidget(motor);
    form->addStretch(1);
    log = named(new QPlainTextEdit, "fpgaLogView");
    log->setReadOnly(true);
    log->setMaximumBlockCount(500);
    log->setFixedHeight(112);
    auto logs = group(form, "控制日志");
    logs->parentWidget()->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    logs->parentWidget()->setObjectName("grpFpgaLog");
    logs->setContentsMargins(9,9,9,9);
    logs->setSpacing(6);
    logs->addWidget(log);
    auto footer = named(new QWidget, "fpgaLogActions");
    auto bottom = new QHBoxLayout(footer);
    bottom->setContentsMargins(0,0,0,0);
    bottom->addWidget(buzzer,0,Qt::AlignVCenter);
    logs->addWidget(footer);
    scroll->setWidget(settings);
    scroll->setMinimumHeight(110);
    stack->addWidget(scroll, 6);
    for (const auto &warning : startupWarnings) record(warning);
    side = named(new QWidget(this), "fpgaSidePanel");
    side->setMinimumWidth(360);
    auto right = new QVBoxLayout(side);
    right->setContentsMargins(4,4,4,4);
    right->setSizeConstraint(QLayout::SetNoConstraint);
    tabs = named(new QTabWidget, "displayTabs");
    tabs->tabBar()->setDrawBase(false);
    right->addWidget(tabs, 1);
    auto page = new QWidget;
    auto v = new QVBoxLayout(page);
    v->setContentsMargins(4, 14, 4, 14);
    v->setSpacing(14);
    table = new ChannelTable(c, edited, changed, ChannelTable::Mode::Integrated);
    v->addWidget(table, 1);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto hint = new QLabel("Q 延迟相对于同组外触发首沿。频率不同时，仅首沿按设定偏移，后续各自计时。");
    hint->setWordWrap(true);
    v->addWidget(hint);
    tabs->addTab(page, "输出通道");
    chart = new TimingChart(nullptr, TimingChart::Mode::Integrated);
    tabs->addTab(chart, "时序预览");
    status = new RunStatusPage(nullptr, RunStatusPage::Mode::Integrated);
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
    connect(start, &QPushButton::clicked, this, [this] {
        if (cancelReturn) cancelReturn("新启动");
        evaluate(true, true);
    });
    connect(link, &QPushButton::clicked, this, [this] {
        if (cancelReturn) cancelReturn("连接切换");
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
        const bool alreadyStopping = cancelPendingStop;
        if (cancelReturn) cancelReturn("人工 STOP");
        if (beforeCommand) beforeCommand();
        const auto st = bridge.controller.snapshot().state;
        // Skip redundant STOP only if the automatic STOP is still in flight or already confirmed IDLE.
        if (alreadyStopping && (st == S::Stopping || st == S::ConnectedIdle)) {
            refresh();
            return;
        }
        bool direct = st == S::Disconnected;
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
void FpgaControlWorkspace::applyActiveLow(ControlConfig &c) const
{
    for (int g : ChannelTable::kIntegratedRowChannels)
        c.channels[g].activeLow = activeLowByChannel_[g];
}

QStringList FpgaControlWorkspace::reloadActiveLowFromIni(const ControlConfig &seed)
{
    if (iniPath_.isEmpty()) return {};
    QSettings ini(iniPath_, QSettings::IniFormat);
    ini.sync();
    ini.beginGroup("FpgaActiveLow");
    const auto keys = ini.childKeys(); // Force lazy INI parsing before applying any changes.
    auto failure = [&](QString action) {
        return QString("[FpgaActiveLow] %1失败 %2 (%3)").arg(action, iniPath_,
            ini.status() == QSettings::FormatError ? "格式错误" : "访问失败");
    };
    QFile source(iniPath_);
    if (ini.status() != QSettings::NoError || (source.exists() && !source.open(QIODevice::ReadOnly)))
        return {failure("读取")};
    source.close();
    constexpr const char *canonical[] = {"Motor1","","","Laser1_CLK","Laser1_Q","Laser2_CLK","Laser2_Q","DAQ"};
    QStringList warnings;
    auto next = activeLowByChannel_;
    QStringList missing;
    for (int g : ChannelTable::kIntegratedRowChannels) {
        QString key = canonical[g];
        if (!keys.contains(key)) {
            const auto spaced = QString(key).replace('_',' ');
            const auto joined = QString(key).remove('_');
            if (keys.contains(spaced)) key = spaced;
            else if (keys.contains(joined)) key = joined;
            else {
                next[g] = seed.channels[g].activeLow;
                missing << key;
                continue;
            }
        }
        const auto value = ini.value(key);
        const bool list = value.metaType().id() == QMetaType::QStringList;
        const auto raw = list ? value.toStringList().join(",") : value.toString();
        const auto token = raw.trimmed();
        next[g] = !list && token == "1";
        if (list || (token != "0" && token != "1"))
            warnings << QString("[FpgaActiveLow] %1=%2 非法，回退 0").arg(key,raw);
    }
    if (ini.status() != QSettings::NoError) return {failure("读取")};
    activeLowByChannel_ = next;
    if (!missing.isEmpty()) {
        for (int g : ChannelTable::kIntegratedRowChannels)
            if (missing.contains(canonical[g])) ini.setValue(canonical[g], int(next[g]));
        ini.sync();
        if (ini.status() != QSettings::NoError) warnings << failure("补写");
    }
    return warnings;
}

void FpgaControlWorkspace::record(QString msg)
{
    log->appendPlainText(QTime::currentTime().toString("[HH:mm:ss] ") + msg);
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
            // Let QScrollArea update its range after the error row expands the form.
            QTimer::singleShot(0, this, [this] {
                if (motor->error->isVisible()) paramScroll_->ensureWidgetVisible(motor->error, 8, 12);
            });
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
    if (save && !locked && !migration.preserveJsonPolarity && !iniPath_.isEmpty())
        for (const auto &warning : reloadActiveLowFromIni(savedConfig)) record(warning);
    ControlConfig c = ControlConfig::makeDefault();
    applyActiveLow(c);
    c.buzzerAlertOnly = buzzer->isChecked();
    c.switches = {motorOn->isChecked(), laser->isChecked(), laser1->isChecked(), laser2->isChecked(), daq->isChecked()};
    motor->direction->setEnabled(!locked && motorOn->isChecked());
    updateReturnControls();
    laser1->setEnabled(c.switches.laser);
    laser2->setEnabled(c.switches.laser);
    warmup->setEnabled(c.waitsForLaser());
    bool waiting = c.waitsForLaser() && warmup->isChecked();
    syncOutputStyle();
    c.motor.stepsPerCycle = motor->steps->text().toUInt();
    table->mirror(c);
    try
    {
        lastSeconds = readWarmupSeconds(seconds, waiting || migration.requiresConfirm);
        c.warmup = {warmup->isChecked(), lastSeconds};
        c.motor = motor->read();
        c.port = resolvedPort();
        table->read(c);
        auto id = run ? QRandomGenerator::global()->generate() : 1u;
        auto p = Paf8Protocol::compile(c, id ? id : 1);
        timingError_.clear();
        lastValidPlan_ = p;
        chart->setPlan(lastValidPlan_);
        table->updateTooltips(c.motor.stepsPerCycle, &p);
        QStringList active;
        if (p.hasDaq) active << "DAQ";
        if (p.hasMotor) active << "Motor1";
        if (c.channelActive(4)) active << "Laser1";
        if (c.channelActive(6)) active << "Laser2";
        QString output = "实际输出：" + active.join(" + ");
        previewText_ = migration.requiresConfirm ? migration.warning :
                     output + QString("  |  基准周期 %1 μs").arg(p.baseCycleTicks / 50., 0, 'g', 9) +
                     (p.asyncRates ? "  |  异步频率" : "") + warmupSummary(p);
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
        chart->setPlan(std::nullopt);
        renderFormErrors(save);
    }
    parameters();
}
void FpgaControlWorkspace::syncOutputStyle()
{
    auto plate = laser->parentWidget();
    auto row = warmup->parentWidget();
    const bool master = laser->isChecked();
    const bool waits = master && (daq->isChecked() || motorOn->isChecked());
    const int level = !master ? 0 : !warmup->isChecked() ? 1 : waits ? 2 : 3;
    if (plate->property("active").isValid() && plate->property("active").toBool() == master &&
        row->property("level").isValid() && row->property("level").toInt() == level) return;
    plate->setProperty("active",master);
    row->setProperty("level",level);
    for (auto widget : {plate,row,static_cast<QWidget *>(seconds),row->findChild<QWidget *>("warmupUnit")}) {
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
        widget->update();
    }
    laser1->update();
    laser2->update();
    warmup->update();
}

void FpgaControlWorkspace::updateReturnControls()
{
    const auto &s = lastSnapshot_;
    const bool idle = s.state == S::ConnectedIdle;
    autoReturn_->setEnabled(idle || s.state == S::Disconnected ||
                            (s.state == S::Running && !s.returning && !s.takeover));
    const bool applicable = s.remaining ? s.returnHasDaq : motorOn->isChecked() && daq->isChecked();
    const bool automatic = applicable && autoReturn_->isChecked();
    returnMotor_->setEnabled(idle && s.verified && s.remaining && !automatic);
    const QString hint = applicable ? "电机与 DAQ 同时运行时，按本圈实发 STEP 自动复位"
        : s.remaining || motorOn->isChecked() ? "纯电机运行不适用自动复位，保留手动“复位本轮”"
        : "自动复位需要同时启用电机与 DAQ";
    autoReturn_->setToolTip(hint);
    returnMotor_->setToolTip(automatic ? QString("已开启自动复位，手动“复位本轮”已禁用") :
        (applicable ? QString() : hint + "\n") + (returnMotor_->isEnabled()
        ? QString("%1返回 %2 STEP").arg(s.returnClockwise?"顺时针":"逆时针").arg(s.remaining)
        : QString("需同一连接下已确认停止的电机步数")));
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
    motor->steps->setEnabled(!locked);
    motor->total->setEnabled(!locked);
    motor->direction->setEnabled(!locked && motorOn->isChecked());
    updateReturnControls();
    table->setEnabled(!locked);
    outputs->setEnabled(!locked);
    syncOutputStyle();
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
    const bool runActive = st == S::Starting || st == S::Running || st == S::Stopping || uncertain;
    if (!stop->property("runActive").isValid() || stop->property("runActive").toBool() != runActive) {
        stop->setProperty("runActive",runActive);
        stop->style()->unpolish(stop);
        stop->style()->polish(stop);
        stop->update();
    }
    stop->setEnabled(st != S::Stopping || cancelPendingStop);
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
