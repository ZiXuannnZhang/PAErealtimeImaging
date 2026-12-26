#pragma once

#include <QCheckBox>
#include <QMouseEvent>
#include <QPainter>

// Keep the original checkboxes, keyboard handling and accessibility interfaces.
// Paint the whole row so the application-wide SVG indicator is never requested.
class CapsuleSwitchStyle final : public QObject
{
public:
    static void install(QCheckBox *box)
    {
        static const QStringList names{"checkAutoReturn", "checkBuzzerAlertOnly", "chkEnableDisplay", "chkTileView",
                                       "chkRealtimeImaging", "chkAutoSave", "chkDiagnosticMode"};
        if (!names.contains(box->objectName())) return;
        box->setMinimumHeight(26);
        // The two display columns share 224 px with the statistics editors.
        QFont face = box->font();
        face.setPixelSize(13);
        box->setMinimumWidth(QFontMetrics(face).horizontalAdvance(box->text()) + 42);
        box->installEventFilter(new CapsuleSwitchStyle(box));
    }

    static void drawTrack(QPainter &p, QRectF track, bool on, bool green)
    {
        const qreal r = track.height()/2;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(on ? (green ? "#2BB65A" : "#367BE8") : "#363C49"));
        p.drawRoundedRect(track, r, r);
        p.setBrush(QColor(on ? "#FFFFFF" : "#C7CEDB"));
        p.drawEllipse(QPointF(on ? track.right()-r : track.left()+r, track.center().y()), r-2, r-2);
    }

private:
    explicit CapsuleSwitchStyle(QCheckBox *box) : QObject(box) {}
    bool pressed_ = false;

    bool eventFilter(QObject *object, QEvent *event) override
    {
        auto box = static_cast<QCheckBox *>(object);
        switch (event->type()) {
        case QEvent::Paint: {
            QPainter p(box);
            p.setRenderHint(QPainter::Antialiasing);
            if (!box->isEnabled()) p.setOpacity(.5);
            p.setPen(box->hasFocus() ? QPen(QColor("#A6C8FF")) : QPen(Qt::NoPen));
            p.setBrush(QColor(box->isDown() ? "#2D3340" : "#232731"));
            p.drawRoundedRect(QRectF(box->rect()).adjusted(.5,.5,-.5,-.5), 8, 8);
            p.setPen(QColor(box->isChecked() ? "#EDF0F5" : "#A6B0BF"));
            p.drawText(box->rect().adjusted(5,0,-36,0), Qt::AlignVCenter | Qt::AlignLeft, box->text());
            drawTrack(p, QRectF(box->width()-33, box->height()/2.-8, 28, 16),
                      box->isChecked(), box->objectName()=="chkAutoSave");
            return true;
        }
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseButtonRelease: {
            auto mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button()!=Qt::LeftButton || !box->isEnabled()) break;
            const bool inside = box->rect().contains(mouse->position().toPoint());
            if (event->type()!=QEvent::MouseButtonRelease) {
                pressed_ = inside;
                box->setDown(inside);
            } else {
                const bool activate = pressed_ && inside;
                pressed_ = false;
                box->setDown(false);
                if (activate) box->click();
            }
            return true;
        }
        case QEvent::Hide:
        case QEvent::EnabledChange:
            pressed_ = false;
            box->setDown(false);
            break;
        default: break;
        }
        return false;
    }
};
