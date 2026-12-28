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
#include <QMainWindow>
#include <QPlainTextEdit>
class MainWindow : public QMainWindow
{
  public:
    MainWindow(QString configPath, std::shared_ptr<paf8::SerialTransport>, bool fast = false,
               PortEnumerator enumerate = paf8::enumerateSerialPorts);
    PortComboBox *portCombo;
    void triggerDeviceChangeForTest() { deviceDebounce_.start(); }
    uint64_t snapshotCalls_ = 0, phaseRefreshCalls_ = 0, evaluations_ = 0;
    QtBridge bridge;
    ChannelTable *table;
    MotorParamPanel *motor;
    TimingChart *chart;
    RunStatusPage *status;
    QTabWidget *tabs;
    QLineEdit *port;
    QCheckBox *motorOn, *laser, *laser1, *laser2, *daq, *warmup;
    QLineEdit *seconds;
    QPushButton *link, *start, *stop, *offline, *reset;
    QLabel *alert, *param;
    QPlainTextEdit *log;
    void refresh();

  protected:
    bool nativeEvent(const QByteArray &, void *, qintptr *) override;
    void closeEvent(QCloseEvent *) override;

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
    QString path;
    ConfigStore::Migration migration;
    QGroupBox *outputs;
    QCheckBox *buzzer;
    paf8::ControlConfig savedConfig;
    uint64_t buzzerRevision = 0;
    bool canSaveBuzzer = false;
    double lastSeconds = 5;
    QLabel *linkState, *fpgaState, *parameterState, *box;
    bool dirty = false, locked = false;
    uint64_t revision = UINT64_MAX;
    std::string lastMessage;
    void record(QString);
    void parameters();
    void evaluate(bool save = false, bool run = false);
};
