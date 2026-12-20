#include "QtBridge.h"
#include <QRegularExpression>
#include <cmath>
QtBridge::QtBridge(std::shared_ptr<paf8::SerialTransport> io, bool fast)
    : controller(io, fast ? 60 : 1000, fast ? 120 : 2000)
{
    timer.setInterval(25);
}
uint32_t parseSteps(QString text, QString field)
{
    bool ok = false;
    auto n = text.trimmed().toUInt(&ok);
    static const QRegularExpression digits("^[0-9]+$");
    if (!ok || !digits.match(text.trimmed()).hasMatch())
        throw std::runtime_error((field + " 请输入 0 到 4294967295 的整数").toStdString());
    return n;
}
double number(QString text, QString field)
{
    bool ok = false;
    double x = text.trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(x))
        throw std::runtime_error((field + " 请输入有效数字").toStdString());
    return x;
}
