#include "QtBridge.h"
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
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

namespace
{
bool validSeconds(double value)
{
    return std::isfinite(value) && value >= 1 && value <= 85 && std::trunc(value) == value;
}

// Keep the raw text (including invalid legacy values) until explicit correction.
class WarmupEdit final : public QLineEdit
{
  public:
    using QLineEdit::QLineEdit;
  protected:
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() != Qt::Key_Up && event->key() != Qt::Key_Down)
            return QLineEdit::keyPressEvent(event);
        const auto value = text().trimmed().toDouble();
        const auto next = value + (event->key() == Qt::Key_Up ? 1 : -1);
        if (validSeconds(value) && validSeconds(next))
            setText(QString::number(int(next)));
    }
};
}

QLineEdit *warmupEditor(double initial)
{
    auto editor = new WarmupEdit(QString::number(initial, 'g', QLocale::FloatingPointShortest));
    editor->setToolTip("预热时间为 1–85 整数秒，↑ / ↓ 每次调整 1 秒。预热期间仅输出 CLK。");
    return editor;
}

double readWarmupSeconds(QLineEdit *editor, bool editable)
{
    bool ok = false;
    const double value = editor->text().trimmed().toDouble(&ok);
    const bool valid = ok && validSeconds(value);
    editor->setEnabled(editable || !valid);
    if (!valid)
        throw std::runtime_error("预热时间须为 1–85 整数秒");
    return value;
}

QString warmupSummary(const paf8::Compiled &p, const QString &prefix)
{
    if (!p.warmupBoundaryTicks)
        return {};
    const auto wait = p.warmupBoundaryTicks - p.laserRefTick;
    return prefix + QString("预热设定 %1 s · 实际等待 %2 s · 仅 CLK")
        .arg(p.settings.warmup.seconds).arg(double(wait) / paf8::kClockHz, 0, 'g', 12);
}
