#pragma once
#include "Paf8Protocol.h"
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
    static constexpr const char *shortNames[] = {"Motor1", "", "", "Laser1 CLK", "Laser1 Q", "Laser2 CLK", "Laser2 Q", "DAQ"};
    int channelForRow(int r) const;
    int rowForChannel(int g) const;
    void setDarkTheme(bool dark);
    ChannelTable(const paf8::ControlConfig &, std::function<void()> changed, std::function<void()> immediate, Mode mode = Mode::Standalone);
    void updateTooltips(uint32_t steps, const paf8::Compiled *plan = nullptr);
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
