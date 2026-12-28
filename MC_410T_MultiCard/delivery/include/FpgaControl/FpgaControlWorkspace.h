#pragma once
#include "ChannelTable.h"
#include "ConfigStore.h"
#include "MotorParamPanel.h"
#include "QtBridge.h"
#include "RunStatusPage.h"
#include "TimingChart.h"
#include "PortComboBox.h"
#include <QElapsedTimer>
#include <QScrollArea>
#include <QWidget>
#include <QPlainTextEdit>
class FpgaControlWorkspace : public QWidget
{
  public:
    FpgaControlWorkspace(QString configPath, std::shared_ptr<paf8::SerialTransport>, bool fast = false,
               PortEnumerator enumerate = paf8::enumerateSerialPorts, QString iniPath = {});
    PortComboBox *portCombo;
    std::mutex startGate;
    QtBridge bridge;
    ChannelTable *table;
    MotorParamPanel *motor;
    TimingChart *chart;
    RunStatusPage *status;
    QTabWidget *tabs;
    QLineEdit *port;
    QAbstractButton *motorOn, *laser, *laser1, *laser2, *daq, *warmup;
    QLineEdit *seconds;
    QPushButton *link, *start, *stop, *offline, *reset, *returnMotor_;
    QCheckBox *autoReturn_;
    std::function<void(QString)> cancelReturn;
    void record(QString);
    bool cancelPendingStop = false;
    void updateReturnControls();
    QLabel *alert, *param;
    QPlainTextEdit *log;
    void refresh();

    std::function<void(const paf8::Compiled &, const paf8::ControlConfig &, bool)> submitted;
    std::function<void()> beforeCommand;
    QWidget *side;
    QLabel *observation;
    void deviceChanged() { deviceDebounce_.start(); }
  private:
    bool fastMode_;
    QTimer evalDebounce_, deviceDebounce_;
    QScrollArea *paramScroll_;
    paf8::ControllerSnapshot lastSnapshot_;
    QElapsedTimer phaseThrottle_;
    QString portError_, timingError_, previewText_;
    std::optional<paf8::Compiled> lastValidPlan_;
    std::string resolvedPort() const;
    void onPortEdited();
    void renderFormErrors(bool save);
    void scheduleEvaluate();
    QString path, iniPath_;
    std::array<bool, 8> activeLowByChannel_{};
    QStringList reloadActiveLowFromIni(const paf8::ControlConfig &seed);
    void applyActiveLow(paf8::ControlConfig &) const;
    ConfigStore::Migration migration;
    void syncOutputStyle();
    QGroupBox *outputs;
    QCheckBox *buzzer;
    paf8::ControlConfig savedConfig;
    uint64_t buzzerRevision = 0;
    bool canSaveBuzzer = false;
    double lastSeconds = 5;
    QLabel *linkState, *fpgaState, *box;
    bool dirty = false, locked = false;
    uint64_t revision = UINT64_MAX;
    std::string lastMessage;
    void parameters();
    void evaluate(bool save = false, bool run = false);
};
