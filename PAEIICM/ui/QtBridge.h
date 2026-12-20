#pragma once
#include "FpgaController.h"
#include <QTimer>
// UI thread reads coherent snapshots. No worker callback holds a widget.
class QtBridge : public QObject
{
  public:
    paf8::FpgaController controller;
    QTimer timer;
    explicit QtBridge(std::shared_ptr<paf8::SerialTransport> io, bool fast);
};
uint32_t parseSteps(QString text, QString field);
double number(QString text, QString field);
