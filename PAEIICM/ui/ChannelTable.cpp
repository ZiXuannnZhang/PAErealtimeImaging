#include "ChannelTable.h"
#include "QtBridge.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QEvent>
#include <algorithm>
#include <cmath>
#include <limits>
using namespace paf8;

int ChannelTable::channelForRow(int r) const
{
    return mode_ == Mode::Integrated ? kIntegratedRowChannels[r] : visible[r];
}

int ChannelTable::rowForChannel(int g) const
{
    for (int r = 0; r < 6; ++r)
        if (channelForRow(r) == g) return r;
    return -1;
}

ChannelTable::ChannelTable(const ControlConfig &c, std::function<void()> changed, std::function<void()> immediate, Mode mode)
    : QTableWidget(6, mode == Mode::Integrated ? 4 : 6), mode_(mode),
      valueColOffset(mode == Mode::Integrated ? 1 : 3)
{
    setObjectName("channelTable");
    if (mode_ == Mode::Integrated)
        setHorizontalHeaderLabels({"输出通道", "周期频率 Hz", "宽度 μs", "延迟 μs"});
    else setHorizontalHeaderLabels({"输出通道", "状态", "低有效", "周期频率 Hz", "宽度 μs", "延迟 μs"});
    verticalHeader()->hide();
    verticalHeader()->setDefaultSectionSize(55);
    setSelectionMode(NoSelection);
    setFocusPolicy(Qt::NoFocus);
    if (mode_ == Mode::Integrated) {
        horizontalHeader()->setMinimumSectionSize(1);
        horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        connect(horizontalHeader(), &QHeaderView::geometriesChanged, this, &ChannelTable::fitColumns);
    } else {
        horizontalHeader()->setMinimumSectionSize(44);
        horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        for (int i = 0; i < 3; i++)
            horizontalHeader()->setSectionResizeMode(i, QHeaderView::Fixed);
        setColumnWidth(0, 181);
        setColumnWidth(1, 64);
        setColumnWidth(2, 66);
    }
    for (int r = 0; r < 6; r++)
    {
        int g = channelForRow(r);
        auto &s = c.channels[g];
        auto label = new QTableWidgetItem(mode_ == Mode::Integrated ? QString() : QString("  %1  (J3-%2)").arg(names[g]).arg(pins[g]));
        label->setFlags(Qt::ItemIsEnabled);
        setItem(r, 0, label);
        if (mode_ == Mode::Integrated) {
            auto cell = new QWidget;
            auto layout = new QVBoxLayout(cell);
            layout->setContentsMargins(0,1,0,1);
            layout->setSpacing(0);
            layout->setAlignment(Qt::AlignCenter);
            for (auto &line : labels_[r]) {
                line = new QLabel;
                line->setAlignment(Qt::AlignCenter);
                layout->addWidget(line);
            }
            labels_[r][0]->setText(shortNames[g]);
            labels_[r][1]->setText(QString("J3-%1").arg(pins[g]));
            labels_[r][1]->setStyleSheet("color:#949CA6;font:11px Consolas;background:transparent;");
            setCellWidget(r, 0, cell);
        } else {
            auto toggle = [&](int col, bool on) {
                auto box = new QCheckBox;
                box->setChecked(on);
                auto cell = new QWidget;
                auto row = new QHBoxLayout(cell);
                row->setContentsMargins(0, 0, 0, 0);
                row->addWidget(box, 0, Qt::AlignCenter);
                setCellWidget(r, col, cell);
                connect(box, &QCheckBox::toggled, this, immediate);
                return box;
            };
            auto state = new QTableWidgetItem;
            state->setFlags(Qt::ItemIsEnabled);
            state->setTextAlignment(Qt::AlignCenter);
            setItem(r, 1, state);
            low[r] = toggle(2, s.activeLow);
        }
        double values[] = {s.frequencyHz, s.widthUs, s.delayUs};
        for (int j = 0; j < 3; j++)
        {
            auto e = fields[r][j] = new QLineEdit(QString::number(values[j], 'g', QLocale::FloatingPointShortest));
            e->setAlignment(Qt::AlignCenter);
            e->setObjectName(QString("ch%1_%2").arg(g).arg(j));
            setCellWidget(r, valueColOffset + j, e);
            connect(e, &QLineEdit::textChanged, this, changed);
        }
    }
    updateTooltips(c.motor.stepsPerCycle);
}
void ChannelTable::commitPendingEdit()
{
    // Persistent cell editors hold the authoritative text even before FocusOut.
    if (auto w = QApplication::focusWidget(); w && isAncestorOf(w))
        w->clearFocus();
}
void ChannelTable::mirror(const ControlConfig &c)
{
    for (int r = 0; r < 6; ++r)
    {
        bool active = c.channelActive(channelForRow(r));
        if (mode_ == Mode::Integrated) {
            auto &lines = labels_[r];
            lines[0]->setStyleSheet(dark_ ? (active ? "color:#6CAEFF;font-weight:bold;" : "color:#8E97A8;") :
                                    active ? "color:#58A6FF;font-weight:bold;" : "color:#AAAAAA;");
            lines[2]->setText(active ? "已启用" : "已关闭");
            lines[2]->setStyleSheet(dark_ ? (active ? "color:#52D67B;" : "color:#8E97A8;") :
                                    active ? "color:#56D364;" : "color:#AAAAAA;");
            const auto description = lines[0]->text()+" "+lines[1]->text()+" "+lines[2]->text();
            item(r,0)->setData(Qt::AccessibleTextRole, description);
            cellWidget(r,0)->setAccessibleName(description);
        } else {
            item(r, 1)->setText(active ? "已启用" : "已关闭");
            item(r, 1)->setForeground(QColor(active ? (dark_ ? "#56D364" : "#087258") : (dark_ ? "#aaaaaa" : "#75879a")));
            item(r, 0)->setForeground(QColor(active ? (dark_ ? "#58A6FF" : "#203952") : (dark_ ? "#aaaaaa" : "#75879a")));
            low[r]->setEnabled(active);
        }
        for (auto field : fields[r])
            field->setEnabled(active);
    }
    updateTooltips(c.motor.stepsPerCycle);
}
void ChannelTable::read(ControlConfig &c) const
{
    for (int r = 0; r < 6; r++)
    {
        int g = channelForRow(r);
        auto &s = c.channels[g];
        if (mode_ == Mode::Standalone) s.activeLow = low[r]->isChecked();
        auto get = [&](int j) {
            return number(fields[r][j]->text(),
                          QString(mode_ == Mode::Integrated ? shortNames[g] : names[g]) + " " + horizontalHeaderItem(valueColOffset + j)->text());
        };
        s.frequencyHz = get(0);
        s.widthUs = get(1);
        s.delayUs = get(2);
    }
}

void ChannelTable::updateTooltips(uint32_t steps, const Compiled *plan)
{
    auto duration = [](double us) {
        return us >= 1000 ? QString::number(us / 1000, 'g', 9) + " ms" : QString::number(us, 'g', 9) + " μs";
    };
    auto value = [](QLineEdit *e) {
        bool ok;
        double x = e->text().trimmed().toDouble(&ok);
        return ok && std::isfinite(x) ? x : std::numeric_limits<double>::quiet_NaN();
    };
    for (int r = 0; r < 6; ++r)
    {
        auto &f = fields[r];
        int g = channelForRow(r);
        double hz = value(f[0]), width = value(f[1]);
        QString frequency = "请输入正数周期频率 (Hz)";
        if (hz > 0 && std::isfinite(1e6 / hz))
        {
            double t = 1e6 / hz;
            frequency = !g && steps > 1 ? QString("基准周期 %1 · 组内 STEP 间隔 %2（每周期 %3 STEP）")
                .arg(duration(t), duration(t / steps)).arg(steps) : "周期 " + duration(t);
        }
        f[0]->setToolTip(frequency);
        f[1]->setToolTip(width > 0 && width * 50 < double(INT64_MAX) ?
            QString("脉宽 %1 μs = %2 ticks (20 ns/tick)").arg(f[1]->text()).arg(std::llround(width * 50)) :
            "请输入正数宽度 (μs)");
        QString delay;
        if (!g)
            delay = "首脉冲延迟（须 ≥ 0.02 μs 用于 DIR 建立，建议 ≥ 100 μs）";
        else if (g == 3 || g == 5)
            delay = "CLK 首沿延迟，含预热，等待时间从最早的 CLK 首沿起算";
        else if (g == 7)
            delay = "相对基准周期起点的首沿延迟（启用预热时自动叠加正式窗口起点 B）";
        else
        {
            double ext = value(fields[rowForChannel(g - 1)][2]), q = value(f[2]), sum = ext + q;
            delay = ext >= 0 && sum >= 0 && sum * 50 < double(UINT32_MAX) + .5 ?
                QString("相对同组 CLK 的设定偏移，未加预热的首沿 = %1 + %2 = %3 μs (%4 ticks)")
                    .arg(ext, 0, 'g', 12).arg(q, 0, 'g', 12).arg(sum, 0, 'g', 12).arg(std::llround(sum * 50)) :
                "请输入有效的外触发和 Q 延迟，绝对首沿须非负 (μs)";
        }
        if (plan && plan->pulses[g].period)
            delay += QString("\n%1实际首沿 %2 ticks（%3 μs）")
                         .arg(g == 4 || g == 6 ? "Q 仅正式窗口，" : "")
                         .arg(plan->pulses[g].delay)
                         .arg(double(plan->pulses[g].delay) / kTicksPerUs, 0, 'g', 12);
        f[2]->setToolTip(delay);
    }
}

void ChannelTable::setDarkTheme(bool dark)
{
    dark_ = dark;
    if (mode_ == Mode::Integrated) {
        setStyleSheet(dark_ ?
                      "QTableWidget{background:#14171C;alternate-background-color:#16191F;gridline-color:#252A33;border:1px solid #2D333F;border-radius:8px;}"
                      "QHeaderView::section{background:#181B21;color:#9AA3B2;padding:5px 1px;font:12px 'Microsoft YaHei UI';border:none;}"
                      "QLabel,QLineEdit{background:transparent;color:#EDF0F5;font-size:12px;}"
                      "QLineEdit{font-family:Consolas;padding:0;border:1px solid transparent;border-radius:0;}"
                      "QLineEdit:focus{border-color:#6CAEFF;} QLineEdit:disabled{color:#6E7787;}" :
                      "QTableWidget{background:#1E1E1E;alternate-background-color:#252526;gridline-color:#3C3C3C;}"
                      "QHeaderView::section{background:#2A2A2A;color:#ddd;padding:5px 1px;font:12px 'Microsoft YaHei';}"
                      "QLabel,QLineEdit{background:transparent;color:#ddd;font-size:12px;}"
                      "QLineEdit{padding:0;border:1px solid transparent;border-radius:0;}"
                      "QLineEdit:focus{border-color:#58A6FF;} QLineEdit:disabled{color:#aaa;}");
        setAlternatingRowColors(true);
        fitColumns();
        return;
    }
    setStyleSheet(dark ? "QTableWidget,QPlainTextEdit,QLineEdit {background:#1E1E1E;color:#ddd;alternate-background-color:#252526;gridline-color:#3C3C3C;} QHeaderView::section {background:#2A2A2A;color:#ddd;}" : "");
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    horizontalHeader()->setMinimumSectionSize(dark ? 68 : 44);
    setAlternatingRowColors(dark);
    update();
}

bool ChannelTable::viewportEvent(QEvent *e)
{
    const auto result = QTableWidget::viewportEvent(e);
    if (mode_ == Mode::Integrated && (e->type() == QEvent::Resize || e->type() == QEvent::Show ||
                                     e->type() == QEvent::FontChange)) fitColumns();
    return result;
}

void ChannelTable::fitColumns()
{
    if (!labels_[5][2] || !horizontalHeaderItem(3)) return;
    const int w = viewport()->width();
    const auto fm = horizontalHeader()->fontMetrics();
    auto header = [&](int col) { return fm.horizontalAdvance(horizontalHeaderItem(col)->text()) + 8; };
    const int name = qMax(header(0), labels_[2][0]->fontMetrics().horizontalAdvance("Laser1 CLK") + 8);
    const int first = qBound(name, qMin(116, w/4), qMax(name, w-header(1)-header(2)-header(3)));
    const int hz = qMax(header(1), (w-first)/3);
    const int width = (w-first-hz)/2;
    setColumnWidth(0, first);
    setColumnWidth(1, hz);
    setColumnWidth(2, width);
    setColumnWidth(3, w-first-hz-width);
    verticalHeader()->setMinimumSectionSize(qMax(54, cellWidget(0,0)->layout()->sizeHint().height()+4));
}
