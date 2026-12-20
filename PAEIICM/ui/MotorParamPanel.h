#pragma once
#include "FpgaConfig.h"
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
class MotorParamPanel : public QGroupBox
{
  public:
    MotorParamPanel(paf8::Motor, std::function<void()>, std::function<void()> immediate);
    QLineEdit *steps, *total;
    QPushButton *direction;
    QLabel *summary, *error;
    paf8::Motor read() const;
};
