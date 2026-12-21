#pragma once
#include "FpgaConfig.h"
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QTableWidget>
class ChannelTable : public QTableWidget
{
    bool dark_ = false;
  public:
    enum class Mode { Standalone, Integrated };
    static constexpr std::array<int, 6> kIntegratedRowChannels{7, 0, 3, 4, 5, 6};
    int channelForRow(int r) const;
    int rowForChannel(int g) const;
    void setDarkTheme(bool dark);
    ChannelTable(const paf8::ControlConfig &, std::function<void()> changed, std::function<void()> immediate, Mode mode = Mode::Standalone);
    void updateTooltips(uint32_t steps);
    void commitPendingEdit();
    void read(paf8::ControlConfig &) const;
    void mirror(const paf8::ControlConfig &);
    QLineEdit *fields[6][3]{};
    QCheckBox *low[6]{};
  private:
    const Mode mode_;
    const int valueColOffset;
    QLabel *labels_[6][3]{};
    bool viewportEvent(QEvent *) override;
    void fitColumns();
};
