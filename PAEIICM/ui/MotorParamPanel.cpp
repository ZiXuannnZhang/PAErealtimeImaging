#include "MotorParamPanel.h"
#include "QtBridge.h"
#include <QFormLayout>
#include <QMouseEvent>
#include <QPainter>

namespace
{
class DirectionCapsuleSwitch final : public QAbstractButton
{
    int origin_ = 0;
    bool dragging_ = false;
    qreal position_ = 0;

    void moveTo(int x)
    {
        dragging_ |= qAbs(x - origin_) > 4;
        if (dragging_) {
            position_ = qBound(0., double(isChecked()) + 2. * (x - origin_) / width(), 1.);
            update();
        }
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() != Qt::LeftButton) return e->ignore();
        origin_ = e->pos().x();
        dragging_ = false;
        setDown(true);
        e->accept();
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (isDown() && e->buttons().testFlag(Qt::LeftButton)) moveTo(e->pos().x());
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (!isDown() || e->button() != Qt::LeftButton) return e->ignore();
        moveTo(e->pos().x());
        setDown(false);
        // Own the entire gesture. A base release would toggle a second time.
        if (dragging_) setChecked(position_ >= .5);
        else if (rect().contains(e->pos())) click();
        dragging_ = false;
        e->accept();
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled()) p.setOpacity(.55);
        p.setBrush(QColor("#121418"));
        p.setPen(QColor(hasFocus() ? "#EEEEEE" : "#3A3E46"));
        p.drawRoundedRect(QRectF(rect()).adjusted(1,1,-1,-1),18,18);
        const auto pos = dragging_ && isDown() ? position_ : qreal(isChecked());
        const bool cw = pos >= .5;
        QRectF slider(3 + pos * width()/2., 3, width()/2. - 6, height()-6);
        p.setBrush(cw ? QColor(88,166,255,38) : QColor(0,212,178,38));
        p.setPen(QPen(QColor(cw ? "#6EB9FF" : "#2DE0C3"),2));
        p.drawRoundedRect(slider,16,16);
        p.setPen(QColor(255,255,255,75));
        p.drawLine(slider.topLeft()+QPointF(16,2),slider.topRight()+QPointF(-16,2));
        for (int i=0; i<2; ++i) {
            QFont face = font();
            face.setBold(i == cw);
            p.setFont(face);
            p.setPen(QColor(i == cw ? "#FFFFFF" : "#949CA6"));
            p.drawText(QRect(i*width()/2,0,width()/2,height()), Qt::AlignCenter, i ? "顺时针" : "逆时针");
        }
    }
public:
    DirectionCapsuleSwitch()
    {
        setFixedHeight(38);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        setFocusPolicy(Qt::StrongFocus);
        setAccessibleName("电机方向，选中为顺时针");
    }
};
}

MotorParamPanel::MotorParamPanel(paf8::Motor m, std::function<void()> changed, std::function<void()> immediate)
    : MotorParamPanel(m, changed, immediate, {}) {}

MotorParamPanel::MotorParamPanel(paf8::Motor m, std::function<void()> changed,
                                 std::function<void()> immediate, Options options) : QGroupBox("单电机")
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
    total = add("editTotalSteps", options.compactLabels ? "电机 STEP 总数" : "电机 STEP 总数（0 = 连续）", m.totalSteps);
    if (options.compactLabels) total->setToolTip("0 表示连续运行");
    if (options.sliderDirection) direction = new DirectionCapsuleSwitch;
    else direction = new QPushButton;
    direction->setObjectName("btnDirection");
    direction->setProperty("kind", "flat");
    direction->setCheckable(true);
    direction->setChecked(m.clockwise);
    auto render = [this, options]() {
        const bool cw = direction->isChecked();
        const auto description = QStringLiteral("%1 · DIR %2 (J3-19)")
            .arg(cw ? QStringLiteral("顺时针") : QStringLiteral("逆时针"),
                 paf8::motor1InitialDirHigh(true, cw) ? QStringLiteral("高") : QStringLiteral("低"));
        if (options.sliderDirection) direction->setToolTip(QStringLiteral("当前：") + description);
        else direction->setText(description);
    };
    render();
    connect(direction, &QAbstractButton::toggled, this, [=] {
        render();
        immediate();
    });
    f->addRow(direction);
    summary = new QLabel(this);
    summary->setObjectName("lblMotorSummary");
    summary->setProperty("role", "value");
    error = new QLabel;
    error->setObjectName("lblFormError");
    error->setProperty("role", "error");
    for (auto label : {summary, error})
    {
        label->setWordWrap(true);
        if (label == summary && !options.showSummary) label->hide();
        else f->addRow(label);
    }
}
paf8::Motor MotorParamPanel::read() const
{
    return {parseSteps(steps->text(), "每周期 STEP 数"), parseSteps(total->text(), "电机 STEP 总数"),
            direction->isChecked()};
}
