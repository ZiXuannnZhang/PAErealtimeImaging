#pragma once
#include "FpgaConfig.h"
#include <QCheckBox>
#include <QLineEdit>
#include <QTableWidget>
class ChannelTable : public QTableWidget
{
    bool dark_ = false;
  public:
    void setDarkTheme(bool dark);
    ChannelTable(const paf8::ControlConfig &, std::function<void()> changed, std::function<void()> immediate);
    void updateTooltips(uint32_t steps);
    void commitPendingEdit();
    void read(paf8::ControlConfig &) const;
    void mirror(const paf8::ControlConfig &);
    QLineEdit *fields[6][3]{};
    QCheckBox *low[6]{};
};
