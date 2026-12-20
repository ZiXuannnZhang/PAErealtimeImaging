#include "ChannelTable.h"
#include "QtBridge.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <cmath>
#include <limits>
using namespace paf8;
ChannelTable::ChannelTable(const ControlConfig &c, std::function<void()> changed, std::function<void()> immediate) : QTableWidget(6, 6)
{
    setObjectName("channelTable");
    setHorizontalHeaderLabels({"输出通道", "状态", "低有效", "周期频率 Hz", "宽度 μs", "延迟 μs"});
    verticalHeader()->hide();
    verticalHeader()->setDefaultSectionSize(55);
    setSelectionMode(NoSelection);
    setFocusPolicy(Qt::NoFocus);
    horizontalHeader()->setMinimumSectionSize(44);
    horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    for (int i = 0; i < 3; i++)
        horizontalHeader()->setSectionResizeMode(i, QHeaderView::Fixed);
    setColumnWidth(0, 181);
    setColumnWidth(1, 64);
    setColumnWidth(2, 66);
    for (int r = 0; r < 6; r++)
    {
        int g = visible[r];
        auto &s = c.channels[g];
        auto label = new QTableWidgetItem(QString("  %1  (J3-%2)").arg(names[g]).arg(pins[g]));
        label->setFlags(Qt::ItemIsEnabled);
        setItem(r, 0, label);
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
        double values[] = {s.frequencyHz, s.widthUs, s.delayUs};
        for (int j = 0; j < 3; j++)
        {
            auto e = fields[r][j] = new QLineEdit(QString::number(values[j], 'g', QLocale::FloatingPointShortest));
            e->setAlignment(Qt::AlignCenter);
            e->setObjectName(QString("ch%1_%2").arg(g).arg(j));
            setCellWidget(r, j + 3, e);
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
        bool active = c.channelActive(visible[r]);
        item(r, 1)->setText(active ? "已启用" : "已关闭");
        item(r, 1)->setForeground(QColor(active ? (dark_ ? "#56D364" : "#087258") : (dark_ ? "#aaaaaa" : "#75879a")));
        item(r, 0)->setForeground(QColor(active ? (dark_ ? "#58A6FF" : "#203952") : (dark_ ? "#aaaaaa" : "#75879a")));
        low[r]->setEnabled(active);
        for (auto field : fields[r])
            field->setEnabled(active);
    }
    updateTooltips(c.motor.stepsPerCycle);
}
void ChannelTable::read(ControlConfig &c) const
{
    for (int r = 0; r < 6; r++)
    {
        int g = visible[r];
        auto &s = c.channels[g];
        s.activeLow = low[r]->isChecked();
        auto get = [&](int j) {
            return number(fields[r][j]->text(),
                          QString(names[g]) + " " + horizontalHeaderItem(3 + j)->text());
        };
        s.frequencyHz = get(0);
        s.widthUs = get(1);
        s.delayUs = get(2);
    }
}

void ChannelTable::updateTooltips(uint32_t steps)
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
        int g = visible[r];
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
            delay = "外触发首沿延迟（激光预热基准取已启用激光器中最早的首 CLK 沿）";
        else if (g == 7)
            delay = "相对基准周期起点的首沿延迟（启用预热时自动叠加正式窗口起点 B）";
        else
        {
            double ext = value(fields[r - 1][2]), q = value(f[2]), sum = ext + q;
            delay = ext >= 0 && sum >= 0 && sum * 50 < double(UINT32_MAX) + .5 ?
                QString("相对同组外触发偏移；绝对首沿 = %1 + %2 = %3 μs (%4 ticks)")
                    .arg(ext, 0, 'g', 12).arg(q, 0, 'g', 12).arg(sum, 0, 'g', 12).arg(std::llround(sum * 50)) :
                "请输入有效的外触发和 Q 延迟，绝对首沿须非负 (μs)";
        }
        f[2]->setToolTip(delay);
    }
}

void ChannelTable::setDarkTheme(bool dark)
{
    dark_ = dark;
    setStyleSheet(dark ? "QTableWidget,QPlainTextEdit,QLineEdit {background:#1E1E1E;color:#ddd;alternate-background-color:#252526;gridline-color:#3C3C3C;} QHeaderView::section {background:#2A2A2A;color:#ddd;}" : "");
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    horizontalHeader()->setMinimumSectionSize(dark ? 68 : 44);
    setAlternatingRowColors(dark);
    update();
}
