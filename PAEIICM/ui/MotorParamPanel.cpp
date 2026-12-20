#include "MotorParamPanel.h"
#include "QtBridge.h"
#include <QFormLayout>
MotorParamPanel::MotorParamPanel(paf8::Motor m, std::function<void()> changed, std::function<void()> immediate) : QGroupBox("单电机")
{
    auto f = new QFormLayout(this);
    auto add = [&](const char *name, QString label, uint32_t x) {
        auto e = new QLineEdit(QString::number(x));
        e->setObjectName(name);
        e->setMinimumWidth(112);
        f->addRow(label, e);
        connect(e, &QLineEdit::textChanged, this, changed);
        return e;
    };
    steps = add("editStepsPerCycle", "每周期 STEP 数", m.stepsPerCycle);
    total = add("editTotalSteps", "电机 STEP 总数（0 = 连续）", m.totalSteps);
    direction = new QPushButton;
    direction->setObjectName("btnDirection");
    direction->setProperty("kind", "flat");
    direction->setCheckable(true);
    direction->setChecked(m.clockwise);
    auto render = [this]() {
        direction->setText(direction->isChecked() ? "顺时针 · DIR 高 (J3-19)" : "逆时针 · DIR 低 (J3-19)");
    };
    render();
    connect(direction, &QPushButton::toggled, this, [=] {
        render();
        immediate();
    });
    f->addRow(direction);
    summary = new QLabel;
    summary->setObjectName("lblMotorSummary");
    summary->setProperty("role", "value");
    error = new QLabel;
    error->setObjectName("lblFormError");
    error->setProperty("role", "error");
    for (auto label : {summary, error})
    {
        label->setWordWrap(true);
        f->addRow(label);
    }
}
paf8::Motor MotorParamPanel::read() const
{
    return {parseSteps(steps->text(), "每周期 STEP 数"), parseSteps(total->text(), "电机 STEP 总数"),
            direction->isChecked()};
}
