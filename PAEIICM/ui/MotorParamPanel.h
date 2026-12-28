#pragma once
#include "FpgaConfig.h"
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QAbstractButton>
#include <QPushButton>
class MotorParamPanel : public QGroupBox
{
  public:
    struct Options { bool sliderDirection = false, showSummary = true, compactLabels = false; };
    MotorParamPanel(paf8::Motor, std::function<void()>, std::function<void()>, Options);
    MotorParamPanel(paf8::Motor, std::function<void()>, std::function<void()> immediate);
    QLineEdit *steps, *total;
    QAbstractButton *direction;
    QLabel *summary, *error;
    paf8::Motor read() const;
};
