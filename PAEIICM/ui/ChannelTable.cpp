#include "ChannelTable.h"
#include "QtBridge.h"
#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <cmath>
using namespace paf8;
ChannelTable::ChannelTable(const ControlConfig &c, std::function<void()> changed) : QTableWidget(6, 6)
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
            connect(box, &QCheckBox::toggled, this, changed);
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
        item(r, 1)->setForeground(QColor(active ? "#087258" : "#75879a"));
        item(r, 0)->setForeground(QColor(active ? "#203952" : "#75879a"));
        low[r]->setEnabled(active);
        for (auto field : fields[r])
            field->setEnabled(active);
    }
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
