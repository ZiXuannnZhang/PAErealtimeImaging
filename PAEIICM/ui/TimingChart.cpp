#include "TimingChart.h"
#include <QMouseEvent>
#include <QLabel>
#include <QMenu>
#include <QWheelEvent>
#include <QPainter>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace
{
bool sameTiming(const paf8::Compiled &a, const paf8::Compiled &b)
{
    for (int g = 0; g < 8; ++g)
    {
        auto &x = a.pulses[g], &y = b.pulses[g];
        if (x.period != y.period || x.width != y.width || x.count != y.count ||
            x.delay != y.delay || x.activeLow != y.activeLow)
            return false;
    }
    return a.cycleTicks == b.cycleTicks && a.groupSize == b.groupSize && a.groupGap == b.groupGap &&
           a.sequenceEnd == b.sequenceEnd && a.warmupBoundaryTicks == b.warmupBoundaryTicks &&
           a.groups == b.groups && a.hasMotor == b.hasMotor && a.clockwise == b.clockwise &&
           a.baseCycleTicks == b.baseCycleTicks;
}

QString microseconds(uint64_t ticks, int digits = 6)
{
    return QString::number(static_cast<double>(ticks) / paf8::kTicksPerUs, 'g', digits);
}

uint64_t boundedTick(long double value, uint64_t maximum)
{
    if (value <= 0)
        return 0;
    if (!std::isfinite(value) || value >= static_cast<long double>(maximum))
        return maximum;
    return static_cast<uint64_t>(std::llround(value));
}
} // namespace

int TimingChart::channelForRow(int row) const
{
    constexpr int original[] = {0, -1, 3, 4, 5, 6, 7};
    constexpr int kIntegratedOrder[] = {7, 0, -1, 3, 4, 5, 6};
    return mode_ == Mode::Integrated ? kIntegratedOrder[row] : original[row];
}

QString TimingChart::rowName(int row) const
{
    const int g = channelForRow(row);
    if (mode_ == Mode::Standalone)
        return g == -1 ? "电机 1 DIR" : g ? paf8::names[g] : "电机 1 STEP";
    if (g == -1) return "Motor1 DIR";
    constexpr const char *labels[] = {"Motor1 STEP", "", "", "Laser1 CLK", "Laser1 Q", "Laser2 CLK", "Laser2 Q", "DAQ"};
    return labels[g];
}

QColor TimingChart::channelColor(int g) const
{
    if (g == 7) return QColor(dark_ ? "#E5A257" : "#2653b5");
    if (g == 0 || g == -1) return QColor(dark_ ? "#5A9CF8" : "#006dc2");
    if (g == 3 || g == 4) return QColor(dark_ ? "#35BBA0" : "#00826b");
    return QColor(dark_ ? "#4CC57A" : "#258753");
}

TimingChart::TimingChart(QWidget *parent, Mode mode) : QWidget(parent), mode_(mode)
{
    setObjectName("timingChart");
    auto layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 8);
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    layout->addStretch();
    hint_ = new QLabel;
    hint_->setWordWrap(true);
    layout->addWidget(hint_);
    setPlan(std::nullopt);
}

void TimingChart::setPlan(const std::optional<paf8::Compiled> &plan)
{
    if (plan_ && plan && sameTiming(*plan_, *plan))
    {
        plan_ = plan;
        update();
        return;
    }
    hoverPx_.reset();
    endDrag();
    plan_ = plan;
    if (plan)
    {
        hint_->setStyleSheet(dark_ ? "color:#bbb" : "color: #49657a; font-size: 13px;");
        hint_->setText(QString("%1 · %2 · 滚轮水平缩放，按住左键左右拖动，双击恢复全览，右键定位。")
                           .arg(plan_->groups ? QString("有限运行 %1 周期").arg(plan_->groups) : "连续运行")
                           .arg(plan_->hasMotor ? QString("每周期 %1 STEP").arg(plan_->groupSize) : "无电机模式"));
        overview();
    }
    else
    {
        hint_->clear();
        update();
    }
}

uint64_t TimingChart::limit() const
{
    return plan_->groups ? plan_->sequenceEnd : uint64_t(INT64_MAX);
}

void TimingChart::jumpOverview()
{
    if (plan_)
        overview();
}

void TimingChart::jumpFirstCycle()
{
    if (plan_)
        setWindow(0, std::max<uint64_t>(1, plan_->baseCycleTicks));
}

void TimingChart::jumpWarmupBoundary()
{
    if (!plan_ || !plan_->warmupBoundaryTicks)
        return;
    const uint64_t base = std::max<uint64_t>(1, plan_->baseCycleTicks);
    const auto span = std::min<uint64_t>(limit(), base <= UINT64_MAX / 2 ? base * 2 : UINT64_MAX);
    const auto b = plan_->warmupBoundaryTicks;
    setWindow(b > span / 2 ? b - span / 2 : 0, span);
}

void TimingChart::contextMenuEvent(QContextMenuEvent *event)
{
    if (!plan_ || !plotRect().contains(event->pos()))
        return event->ignore();
    QMenu menu(this);
    menu.addAction("恢复全览", this, &TimingChart::jumpOverview);
    menu.addAction("跳转首周期", this, &TimingChart::jumpFirstCycle);
    menu.addAction("跳转预热边界 B", this, &TimingChart::jumpWarmupBoundary)
        ->setEnabled(plan_->warmupBoundaryTicks > 0);
    menu.exec(event->globalPos());
}

uint64_t TimingChart::tickAt(int px, int w) const
{
    return start_ + span_ / w * px + (span_ % w) * px / w;
}

QString TimingChart::hoverText() const
{
    auto plot = plotRect();
    if (!hoverPx_ || *hoverPx_ < plot.left() || *hoverPx_ > plot.right())
        return {};
    auto tick = tickAt(*hoverPx_ - plot.left(), plot.width());
    double us = double(tick) / paf8::kTicksPerUs;
    QString label = us < 1000 ? QString("t = %1 μs").arg(us, 0, 'f', 2) :
                    us < 1e6 ? QString("t = %1 ms").arg(us / 1000, 0, 'f', 3) :
                               QString("t = %1 s").arg(us / 1e6, 0, 'f', 6);
    if (span_ < 5000)
        label += QString(" (%1 ticks)").arg(tick);
    return label;
}

void TimingChart::leaveEvent(QEvent *event)
{
    hoverPx_.reset();
    update();
    QWidget::leaveEvent(event);
}

void TimingChart::overview()
{
    setWindow(0, plan_->groups ? plan_->sequenceEnd : plan_->warmupBoundaryTicks + uint64_t(plan_->baseCycleTicks) * 4);
}

void TimingChart::setWindow(uint64_t start, uint64_t span)
{
    span_ = std::clamp<uint64_t>(span, 1, limit());
    start_ = std::min(start, limit() - span_);
    update();
}

QRect TimingChart::plotRect() const
{
    if (!plan_)
        return {};
    const int top = plan_->warmupBoundaryTicks ? 34 : 12;
    const int h = (hint_->y() - top - 31) / 7 * 7;
    const int left = mode_ == Mode::Integrated ? 98 : 149;
    const int rightPad = 16;
    return width() > left + rightPad && h >= 56 ? QRect(left, top, width() - left - rightPad, h) : QRect{};
}

QRect TimingChart::rowGeometry(int row) const
{
    auto plot = plotRect();
    if (row < 0 || row >= 7 || plot.isEmpty())
        return {};
    const int h = plot.height() / 7;
    return {plot.left(), plot.top() + row * h, plot.width(), h};
}

void TimingChart::wheelEvent(QWheelEvent *event)
{
    const auto plot = plotRect();
    const double steps = event->angleDelta().y() / 120.0;
    if (!plot.contains(event->position().toPoint()) || steps == 0)
        return event->ignore();
    endDrag();
    const auto alpha = std::clamp((event->position().x() - plot.left()) / plot.width(), 0.0, 1.0);
    const long double anchor = start_ + alpha * static_cast<long double>(span_);
    const auto maximum = limit();
    const auto scaled = span_ * std::pow(0.8L, static_cast<long double>(steps));
    auto span = std::max<uint64_t>(1, boundedTick(scaled, maximum));
    if (steps > 0 && span == span_ && span > 1)
        --span;
    if (steps < 0 && span == span_ && span < maximum)
        ++span;
    setWindow(boundedTick(anchor - alpha * static_cast<long double>(span), maximum - span), span);
    event->accept();
}

void TimingChart::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !plotRect().contains(event->position().toPoint()))
        return event->ignore();
    hoverPx_.reset();
    update();
    dragging_ = true;
    dragStartX_ = event->position().x();
    dragStartTick_ = start_;
    setCursor(Qt::ClosedHandCursor);
    event->accept();
}

void TimingChart::mouseMoveEvent(QMouseEvent *event)
{
    const auto plot = plotRect();
    if (!dragging_)
    {
        if (plot.contains(event->pos()))
            hoverPx_ = event->pos().x();
        else
            hoverPx_.reset();
        update();
        return;
    }
    if (!(event->buttons() & Qt::LeftButton) || plot.isEmpty())
        return event->ignore();
    const long double dx = event->position().x() - dragStartX_;
    setWindow(dx == 0 ? dragStartTick_ : boundedTick(dragStartTick_ - dx * span_ / plot.width(), limit() - span_), span_);
    event->accept();
}

void TimingChart::endDrag()
{
    dragging_ = false;
    unsetCursor();
}

void TimingChart::mouseReleaseEvent(QMouseEvent *event)
{
    if (!dragging_ || event->button() != Qt::LeftButton)
        return event->ignore();
    endDrag();
    event->accept();
}

void TimingChart::focusOutEvent(QFocusEvent *event)
{
    endDrag();
    QWidget::focusOutEvent(event);
}

void TimingChart::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !plotRect().contains(event->position().toPoint()))
        return event->ignore();
    endDrag();
    overview();
    event->accept();
}

// Lower bound via the group containing tick. The last, partial group is
// bounded by the actual CONFIG count in both the preview and the test API.
uint64_t TimingChart::firstEdge(int slot, uint64_t tick) const
{
    const auto &pulse = plan_->pulses.at(slot);
    if (tick <= pulse.delay)
        return 0;
    uint64_t relative = tick - pulse.delay;
    uint64_t base = 0;
    if (!slot)
    {
        base = relative / plan_->cycleTicks * plan_->groupSize;
        relative %= plan_->cycleTicks;
    }
    const auto n = (relative + pulse.period - 1) / pulse.period;
    return base + (slot ? n : std::min<uint64_t>(n, plan_->groupSize));
}

std::vector<uint64_t> TimingChart::visibleEdges(int slot) const
{
    std::vector<uint64_t> result;
    if (!plan_ || !plan_->pulses.at(slot).period)
        return result;
    const auto count = plan_->pulses[slot].count;
    for (auto i = firstEdge(slot, start_); !count || i < count; ++i)
    {
        auto edge = plan_->edge(slot, i);
        if (edge >= start_ + span_ || result.size() == 4096)
            break;
        result.push_back(edge);
    }
    return result;
}

void TimingChart::paintEvent(QPaintEvent *)
{
    stats_ = {};
    QPainter p(this);
    p.fillRect(rect(), dark_ ? QColor("#13161B") : QColor(Qt::white));
    if (!plan_)
    {
        p.setPen(QColor((dark_ ? "#cccccc" : "#58697c")));
        p.drawText(rect(), Qt::AlignCenter, "请先修正参数以预览时序");
        return;
    }
    const auto plot = plotRect();
    if (plot.isEmpty())
        return;
    const int top = plot.top(), left = plot.left(), w = plot.width(), right = left + w;
    const int rowH = plot.height() / 7;
    const int bottom = top + 7 * rowH;
    QFont mainFont("Microsoft YaHei UI");
    mainFont.setPixelSize(14);
    auto small = mainFont;
    small.setPixelSize(12);
    p.setFont(small);
    for (int r = 0; r < 7; r += 2)
        p.fillRect(10, top + r * rowH, right - 10, rowH, QColor((dark_ ? "#1C1F26" : "#f4f8fc")));
    p.setPen(QColor((dark_ ? "#bbbbbb" : "#526a81")));
    const bool integrated = mode_ == Mode::Integrated;
    if (integrated)
        p.drawText(QRect(8, bottom, left - 12, 28), Qt::AlignCenter, "时间 μs");
    else
        p.drawText(QRect(16, bottom, left - 18, 28), Qt::AlignVCenter, "时间 μs");
    // Relative scale avoids identical labels when zooming far from t = 0.
    const bool relative = start_ / span_ > 1000;
    const int divisions = w >= 840 ? 8 : w >= 465 ? 4 :
                          mode_ == Mode::Integrated && w < 245 ? 1 : 2;
    for (int i = 0; i <= divisions; ++i)
    {
        const int x = left + w * i / divisions;
        p.setPen(QColor((dark_ ? "#2D333F" : "#dce5ee")));
        p.drawLine(x, top, x, bottom);
        if ((span_ < uint64_t(divisions)) && i && i != divisions)
            continue;
        auto offset = span_ / divisions * i + span_ % divisions * i / divisions;
        auto label = microseconds(relative ? offset : start_ + offset, 5);
        if (relative)
            label.prepend('+');
        p.setPen(QColor((dark_ ? "#bbbbbb" : "#526a81")));
        const int textWidth = p.fontMetrics().horizontalAdvance(label) + 2;
        const int drawX = integrated ? std::clamp(x - textWidth / 2, left, std::max(left, right - textWidth))
                                     : std::min(right - textWidth, x - textWidth / 2);
        p.drawText(QRect(drawX, bottom, textWidth, 28), Qt::AlignCenter, label);
    }

    QFont nameFont = mainFont, pinFont("Consolas"), stateFont = small;
    const bool compact = rowH < 52;
    nameFont.setPixelSize(compact ? 11 : 12);
    nameFont.setBold(true);
    pinFont.setPixelSize(compact ? 10 : 11);
    stateFont.setPixelSize(compact ? 10 : 11);
    const int lineH = compact ? rowH / 3 : QFontMetrics(nameFont).height();
    for (int row = 0; row < 7; ++row)
    {
        const int g = channelForRow(row), y = rowGeometry(row).top();
        const bool dir = g == -1;
        const auto &pulse = plan_->pulses[dir ? 0 : g];
        const bool enabled = pulse.period != 0;
        const QColor line = channelColor(g);
        const QString name = rowName(row);
        // Preview-only timing plans may have no serialized CONFIG payload.
        const bool dirHigh = plan_->config.size() > 1
            ? (plan_->config[1] & 1) != 0
            : paf8::motor1InitialDirHigh(plan_->hasMotor, plan_->clockwise);
        QString sub = dir ? QStringLiteral("%1 · %2").arg(dirHigh ? "高" : "低", plan_->clockwise ? "顺时针" : "逆时针")
                          : pulse.activeLow ? "低有效" : "高有效";
        if (!enabled)
            sub = "未启用";
        const auto pin = QString("J3-%1").arg(dir ? 19 : paf8::pins[g]);
        if (integrated)
        {
            QRect label(8, y + (rowH - 3 * lineH) / 2, left - 12, lineH);
            auto drawLine = [&](const QFont &font, const char *color, const QString &text) {
                p.setFont(font);
                p.setPen(QColor(color));
                p.drawText(label, Qt::AlignCenter, text);
                label.translate(0, lineH);
            };
            drawLine(nameFont, enabled ? "#6CAEFF" : "#8E97A8", name);
            drawLine(pinFont, enabled ? "#9AA3B2" : "#6E7787", pin);
            drawLine(stateFont, enabled ? "#8E97A8" : "#6E7787", sub);
        }
        else
        {
            p.setFont(mainFont);
            p.setPen(enabled ? QColor((dark_ ? "#eeeeee" : "#162e48")) : QColor("#74889a"));
            p.drawText(QRect(18, y, left - 20, rowH / 2), Qt::AlignBottom, name);
            p.setFont(small);
            p.setPen(QColor((dark_ ? "#bbbbbb" : "#526a81")));
            p.drawText(QRect(18, y + rowH / 2, left - 20, rowH / 2), Qt::AlignTop, pin + "  ·  " + sub);
        }
        if (!enabled)
            continue;
        const int high = y + rowH / 4, low = y + rowH * 3 / 4;
        const int idle = pulse.activeLow ? high : low, active = pulse.activeLow ? low : high;
        p.setPen(QPen(line, 1.6));
        if (dir)
        {
            const int level = dirHigh ? high : low;
            p.drawLine(left, level, right, level);
            continue;
        }
        // Sparse windows can be traced exactly, including a pulse that
        // falls on the closing boundary of a finite run.
        const auto first = firstEdge(g, start_ >= pulse.width ? start_ - pulse.width + 1 : 0);
        const auto stop = firstEdge(g, start_ + span_);
        const auto last = pulse.count ? std::min<uint64_t>(pulse.count, stop) : stop;
        if (last <= first + uint64_t(w))
        {
            auto position = [&](uint64_t t) { return left + (static_cast<long double>(t) - start_) * w / span_; };
            p.save();
            p.setClipRect(left, y, w + 1, rowH);
            QPolygonF trace;
            trace << QPointF(left, idle);
            for (auto i = first; i < last; ++i)
            {
                const auto rise = plan_->edge(g, i);
                const auto x = position(rise), x2 = position(rise + pulse.width);
                if (rise < start_)
                    trace.clear();
                else
                    trace << QPointF(x, idle);
                trace << QPointF(std::max<long double>(left, x), active)
                      << QPointF(std::min<long double>(right, x2), active);
                if (rise + pulse.width <= start_ + span_)
                    trace << QPointF(x2, idle);
            }
            if (trace.back().x() < right)
                trace << QPointF(right, idle);
            p.drawPolyline(trace);
            p.restore();
            continue;
        }
        // Sample one pixel interval at a time. Test for transitions within
        // the interval too, so a subpixel pulse cannot disappear by aliasing.
        int previous = idle;
        QVector<QRect> bands;
        QVector<QLine> lines;
        int bandStart = -1, levelStart = 0;
        auto flushBand = [&](int end) {
            if (bandStart < 0)
                return;
            if (end - bandStart == 1)
                lines.append(QLine(left + bandStart, high, left + bandStart, low));
            else
                bands.append(QRect(left + bandStart, high, end - bandStart, low - high + 1));
            bandStart = -1;
        };
        for (int x = 0; x < w; ++x)
        {
            const auto begin = tickAt(x, w), end = tickAt(x + 1, w);
            const auto index = firstEdge(g, begin);
            const bool started =
                index && (!pulse.count || index <= pulse.count) && plan_->edge(g, index - 1) + pulse.width > begin;
            const bool next = !pulse.count || index < pulse.count;
            const auto rise = next ? plan_->edge(g, index) : UINT64_MAX;
            const int level = started || rise == begin ? active : idle;
            bool transition = level != previous || (next && rise > begin && rise < end);
            if (transition && bandStart < 0)
                bandStart = x;
            if (!transition)
                flushBand(x);
            if (level != previous)
            {
                if (x > 0)
                    lines.append(QLine(left + levelStart, previous, left + x, previous));
                levelStart = x;
            }
            previous = level;
        }
        flushBand(w);
        lines.append(QLine(left + levelStart, previous, right, previous));
        for (auto &band : bands)
            // Preserve the original 1.6 px square-cap stroke, including its leading half-width.
            p.fillRect(QRectF(band).adjusted(-.8, -.8, -.2, -.2), line);
        p.drawLines(lines);
        stats_.drawCallCount += bands.size() + 1;
        stats_.bandRectCount += bands.size();
        stats_.lineCount += lines.size();
    }
    const auto b = plan_->warmupBoundaryTicks;
    if (b && b >= start_ && b <= start_ + span_)
    {
        const int x = left + int(double(b - start_) / span_ * w);
        p.setPen(QPen(QColor((dark_ ? "#E5A257" : "#aa490c")), 2, Qt::DashLine));
        p.drawLine(x, top, x, bottom);
        p.setFont(mainFont);
        const QString label = QString("仅 CLK 预热结束 / 正式窗口 B = %1 s").arg(double(b) / paf8::kClockHz, 0, 'g', 12);
        int width = p.fontMetrics().horizontalAdvance(label) + 8;
        p.drawText(QRect(std::max(0, std::min(x - width / 2, right - width)), top - 26, width, 23),
                   Qt::AlignCenter, label);
    }
    if (auto label = hoverText(); !label.isEmpty())
    {
        p.setFont(small);
        int x = *hoverPx_, width = p.fontMetrics().horizontalAdvance(label) + 18;
        int origin = x + 8 + width <= right ? x + 8 : std::max(0, x - width - 8);
        p.setPen(QPen(QColor((dark_ ? "#cccccc" : "#36546d")), 1, Qt::DashLine));
        p.drawLine(x, top, x, bottom);
        QRect badge(origin, top + 3, width, 24);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor((dark_ ? "#5A9CF8" : "#203952")));
        p.drawRoundedRect(badge, 10, 10);
        p.setPen(Qt::white);
        p.drawText(badge, Qt::AlignCenter, label);
    }
}

void TimingChart::setDarkTheme(bool dark)
{
    dark_ = dark;
    setStyleSheet(dark ? "QTableWidget,QPlainTextEdit,QLineEdit {background:#13161B;color:#ddd;alternate-background-color:#252526;gridline-color:#2D333F;} QHeaderView::section {background:#1C1F26;color:#ddd;}" : "");
    update();
}
