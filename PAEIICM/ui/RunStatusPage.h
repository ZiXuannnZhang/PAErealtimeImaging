#pragma once
#include "FpgaController.h"
#include <QWidget>
#include <array>

class QLabel;
class QTableWidget;
class QPlainTextEdit;

class RunStatusPage : public QWidget
{
    bool dark_ = false;
  public:
    void setDarkTheme(bool dark);
    explicit RunStatusPage(QWidget *parent = nullptr);
    void refreshPhase(const paf8::ControllerSnapshot &snapshot);
    void refresh(const paf8::ControllerSnapshot &snapshot);

  private:
    std::array<QLabel *, 6> telemetry{};
    QLabel *freshness, *phase;
    QTableWidget *table;
    QPlainTextEdit *details;
};
