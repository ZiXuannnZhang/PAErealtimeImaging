#include "RunStatusPage.h"
#include <QDateTime>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QVBoxLayout>

RunStatusPage::RunStatusPage(QWidget *parent) : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);
    phase = new QLabel;
    phase->setObjectName("lblPhase");
    phase->setWordWrap(true);
    phase->setProperty("role", "value");
    layout->addWidget(phase);
    freshness = new QLabel(this);
    freshness->setObjectName("lblStatusFreshness");
    layout->addWidget(freshness);
    auto *grid = new QGridLayout;
    const QStringList titles{"板端状态", "运行编号", "接收时间", "故障码", "输出空闲", "数据来源"};
    for (int i = 0; i < 6; ++i)
    {
        const int col = i % 3;
        const int row = i / 3 * 2;
        auto *label = new QLabel(titles[i], this);
        label->setStyleSheet("color:#536982;font-size:13px;");
        grid->addWidget(label, row, col);
        telemetry[i] = new QLabel(this);
        telemetry[i]->setObjectName(QString("telemetry%1").arg(i));
        telemetry[i]->setStyleSheet("color:#15578a;font-weight:600;font-size:16px;");
        grid->addWidget(telemetry[i], row + 1, col);
        grid->setColumnStretch(col, 1);
    }
    layout->addLayout(grid);
    table = new QTableWidget(6, 4, this);
    table->setObjectName("statusTable");
    table->setHorizontalHeaderLabels({"输出通道", "引脚", "实测计数", "计划计数"});
    table->horizontalHeaderItem(3)->setToolTip("有限运行的计划计数包含预热脉冲");
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->setFocusPolicy(Qt::NoFocus);
    table->verticalHeader()->hide();
    table->verticalHeader()->setMinimumSectionSize(26);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    table->setColumnWidth(1, 92);
    table->setMinimumHeight(202);
    for (int row = 0; row < 6; ++row)
    {
        const int g = paf8::visible[row];
        table->setItem(row, 0, new QTableWidgetItem(QString::fromUtf8(paf8::names[g])));
        table->setItem(row, 1, new QTableWidgetItem(QString("J3-%1").arg(paf8::pins[g])));
        table->setItem(row, 2, new QTableWidgetItem);
        table->setItem(row, 3, new QTableWidgetItem);
        for (int col = 0; col < 4; ++col)
            table->item(row, col)->setTextAlignment(Qt::AlignCenter);
    }
    layout->addWidget(table, 1);
    layout->addWidget(new QLabel("最近一帧 STATUS  ·  十六进制", this));
    details = new QPlainTextEdit(this);
    details->setObjectName("statusDetails");
    details->setReadOnly(true);
    details->setStyleSheet("background:#f6faff;color:#355575;font:13px 'Consolas';");
    details->setFixedHeight(72);
    layout->addWidget(details);
    refresh({});
}

void RunStatusPage::refreshPhase(const paf8::ControllerSnapshot &s)
{
    using State = paf8::ControllerState;
    QString text = s.firmwareMinor ? QString("PAF8 v6.%1").arg(s.firmwareMinor) : "固件未连接";
    if (s.state == State::Running && !s.takeover)
    {
        auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - s.runOrigin);
        double remaining = double(s.warmupBoundaryTicks) / paf8::kClockHz - elapsed.count();
        if (remaining > 0)
            text +=
            QString("  ·  激光预热中（估算剩余 %1 s，依据实际等待 B）· 仅激光输出，电机与 DAQ 等待中")
                .arg(remaining, 0, 'f', 1);
        else if (s.hasPlanSummary && s.plannedFinite)
        {
            double total = double(s.plannedSequenceEnd - s.warmupBoundaryTicks) / paf8::kClockHz;
            int precision = total < 10 ? 2 : 1;
            text += QString("  ·  正式运行中 · 已运行 %1 s / 预计 %2 s")
                .arg(std::max(0., -remaining), 0, 'f', precision).arg(total, 0, 'f', precision);
        }
        else if (s.hasPlanSummary)
            text += QString("  ·  正式运行中（连续）· 已运行 %1 s").arg(std::max(0., -remaining), 0, 'f', 1);
    }
    else if (!s.message.empty())
        text += "  ·  " + QString::fromStdString(s.message);
    phase->setText(text);
}

void RunStatusPage::refresh(const paf8::ControllerSnapshot &s)
{
    using State = paf8::ControllerState;
    refreshPhase(s);
    const bool live = s.report && !s.stale && s.state == State::Running;
    const bool outdated = s.stale || s.state == State::Uncertain;
    const QString note = !s.report  ? "暂无板端计数"
                         : outdated ? "断线或停止未确认 · 已过期历史"
                         : live     ? "实时回报"
                                    : "最近有效回报 · 历史计数";
    freshness->setText(note);
    freshness->setStyleSheet(QString("font-weight:600;color:%1;").arg(outdated ? (dark_ ? "#FFA657" : "#a34700") : (dark_ ? "#00D4B2" : "#0078d4")));
    const QString blank = "—";
    if (s.report)
    {
        const auto &frame = *s.report;
        static const QStringList states{"IDLE", "ARMED", "RUNNING", "DONE", "FAULT"};
        telemetry[0]->setText(states.value(frame.state, blank));
        telemetry[1]->setText(QString::number(frame.runId));
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(s.receivedAt.time_since_epoch()).count();
        telemetry[2]->setText(QDateTime::fromMSecsSinceEpoch(ms).toString("HH:mm:ss.zzz"));
        telemetry[3]->setText(QString::number(frame.fault));
        telemetry[4]->setText(frame.quiescent ? "是" : "否");
        telemetry[5]->setText("STATUS · 0xB9");
    }
    else
        for (auto *label : telemetry)
            label->setText(blank);
    for (int row = 0; row < 6; ++row)
    {
        const int g = paf8::visible[row];
        auto planned = table->item(row, 3);
        planned->setText(!s.hasPlanSummary ? blank : !s.plannedActive[g] ? "未启用" :
                         s.plannedFinite ? QString::number(s.plannedCounts[g]) : "连续 (∞)");
        planned->setForeground(QColor(s.hasPlanSummary && !s.plannedActive[g] ? (dark_ ? "#aaaaaa" : "#75879a") : (dark_ ? "#58A6FF" : "#15578a")));
        auto *item = table->item(row, 2);
        const auto count = s.report ? s.report->counts[paf8::visible[row]] : 0;
        const bool full = count == UINT32_MAX;
        item->setText(!s.report ? blank : QString::number(count) + (full ? " · 已达计数上限" : ""));
        item->setForeground(QColor(full ? (dark_ ? "#FFA657" : "#a34700") : outdated ? (dark_ ? "#aaaaaa" : "#63758a") : (dark_ ? "#58A6FF" : "#15578a")));
    }
    const auto raw = QByteArray(reinterpret_cast<const char *>(s.raw.data()), s.raw.size());
    const auto hex = s.report ? QString::fromLatin1(raw.toHex(' ').toUpper()) : blank;
    if (details->toPlainText() != hex)
        details->setPlainText(hex);
}

void RunStatusPage::setDarkTheme(bool dark)
{
    if (dark != dark_) {
        const int margin = dark ? 8 : 14;
        layout()->setContentsMargins(margin, 12, margin, 12);
        auto *header = table->horizontalHeader();
        header->setSectionResizeMode(0, dark ? QHeaderView::ResizeToContents : QHeaderView::Stretch);
        header->setSectionResizeMode(1, dark ? QHeaderView::ResizeToContents : QHeaderView::Fixed);
        if (!dark)
            table->setColumnWidth(1, 92);
    }
    dark_ = dark;
    setStyleSheet(dark ? "QTableWidget,QPlainTextEdit,QLineEdit {background:#1E1E1E;color:#ddd;alternate-background-color:#252526;gridline-color:#3C3C3C;} QHeaderView::section {background:#2A2A2A;color:#ddd;}" : "");
    for (auto label : findChildren<QLabel*>())
        label->setStyleSheet(dark ? "color:#ddd" : "color:#536982");
    for (auto label : telemetry)
        label->setStyleSheet(dark ? "color:#58A6FF;font-weight:600" : "color:#15578a;font-weight:600;font-size:16px");
    details->setStyleSheet(dark ? "background:#1E1E1E;color:#ddd;font:13px Consolas" : "background:#f6faff;color:#355575;font:13px Consolas");
    update();
}
