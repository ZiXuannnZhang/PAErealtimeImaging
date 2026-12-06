// 显示渲染掩膜测试（TASKS/环形显示层优化_显示掩膜与毫米坐标_20260928-003123.md
// 「验收 1」）：renderFrame 掩膜断言 + 默认恒等 + PNG 写入器掩膜行为。
//
// 基线参照：baselineRenderFrame / baselineRenderPng 为 fb6370b（本分支基线）中
// renderFrame / capturePngWriter render lambda 的逐字转录（沿
// ring_enhancer_parity_test 的内嵌参考实现先例），用于证明：
//   1) 掩膜关闭（默认参数）时与新实现输出逐位一致；
//   2) 掩膜启用后掩膜内=0、掩膜外与基线逐位一致；
//   3) PNG 写入器掩膜关闭/开启输出与预期逐位一致（环内块全掩→0、环外不变）。
// 运行需 offscreen 平台（同 diagnostic_dialog_test 先例：QT_QPA_PLATFORM=offscreen）。
#include "ImagingDisplayWindow.h"
#include "RingDisplayRender.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QThreadPool>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <random>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char *msg)
{
    if (!cond) {
        std::printf("FAIL: %s\n", msg);
        ++g_failures;
    }
}

// ── 基线逐字转录（fb6370b：src/ImagingDisplayWindow.cpp renderFrame）──────
QImage baselineRenderFrame(const float *buf, int dn, double lo, double hi)
{
    if (!buf || dn <= 0) return QImage();
    const double span = hi - lo;
    QImage img(dn, dn, QImage::Format_Grayscale8);
    constexpr int kBlock = 32;
    for (int x0 = 0; x0 < dn; x0 += kBlock) {
        const int xEnd = qMin(x0 + kBlock, dn);
        for (int r0 = 0; r0 < dn; r0 += kBlock) {
            const int rEnd = qMin(r0 + kBlock, dn);
            uchar *lines[kBlock];
            for (int r = r0; r < rEnd; ++r)
                lines[r - r0] = img.scanLine(r);
            for (int x = x0; x < xEnd; ++x) {
                const float *col = buf + static_cast<size_t>(x) * dn;
                for (int r = r0; r < rEnd; ++r) {
                    const double v = col[r];
                    double t = 0.0;
                    if (std::isfinite(v) && span > 0.0)
                        t = (v - lo) / span;
                    t = qBound(0.0, t, 1.0);
                    lines[r - r0][x] = static_cast<uchar>(t * 255.0);
                }
            }
        }
    }
    return img;
}

// ── 基线逐字转录（fb6370b：capturePngWriter render lambda）───────────────
QImage baselineRenderPng(const float *buf, int srcN, const RingImageWidget::Range &r)
{
    constexpr int kOut = 1600;
    QImage img(kOut, kOut, QImage::Format_ARGB32);
    const double lo = r.lower;
    const double span = r.upper - r.lower;
    for (int y = 0; y < kOut; ++y) {
        const int y0 = y * srcN / kOut;
        const int y1 = std::max(y0 + 1, (y + 1) * srcN / kOut);
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < kOut; ++x) {
            const int x0 = x * srcN / kOut;
            const int x1 = std::max(x0 + 1, (x + 1) * srcN / kOut);
            double s = 0.0;
            int cnt = 0;
            for (int sx = x0; sx < x1; ++sx) {
                for (int sy = y0; sy < y1; ++sy) {
                    const double v = buf[static_cast<size_t>(sx) * srcN + sy];
                    if (std::isfinite(v)) { s += v; ++cnt; }
                }
            }
            double t = 0.0;
            if (cnt > 0 && span > 0.0)
                t = (s / cnt - lo) / span;
            t = qBound(0.0, t, 1.0);
            const int g = static_cast<int>(t * 255.0 + 0.5);
            line[x] = qRgba(g, g, g, 255);
        }
    }
    return img;
}

// 掩膜启用时的 PNG 预期：掩膜内源像素按 0 参与块平均（与新实现同式）
QImage expectedMaskedRenderPng(const float *buf, int srcN,
                               const RingImageWidget::Range &r,
                               const std::vector<ringdisplay::RowSpan> &rows)
{
    constexpr int kOut = 1600;
    QImage img(kOut, kOut, QImage::Format_ARGB32);
    const double lo = r.lower;
    const double span = r.upper - r.lower;
    for (int y = 0; y < kOut; ++y) {
        const int y0 = y * srcN / kOut;
        const int y1 = std::max(y0 + 1, (y + 1) * srcN / kOut);
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < kOut; ++x) {
            const int x0 = x * srcN / kOut;
            const int x1 = std::max(x0 + 1, (x + 1) * srcN / kOut);
            double s = 0.0;
            int cnt = 0;
            for (int sx = x0; sx < x1; ++sx) {
                for (int sy = y0; sy < y1; ++sy) {
                    double v = buf[static_cast<size_t>(sx) * srcN + sy];
                    if (rows[static_cast<size_t>(sy)].covers(sx))
                        v = 0.0;
                    if (std::isfinite(v)) { s += v; ++cnt; }
                }
            }
            double t = 0.0;
            if (cnt > 0 && span > 0.0)
                t = (s / cnt - lo) / span;
            t = qBound(0.0, t, 1.0);
            const int g = static_cast<int>(t * 255.0 + 0.5);
            line[x] = qRgba(g, g, g, 255);
        }
    }
    return img;
}

bool imagesBitwiseEqual(const QImage &a, const QImage &b)
{
    if (a.size() != b.size() || a.format() != b.format()) return false;
    const auto pixelBytes = static_cast<size_t>(a.width()) * (a.depth() / 8);
    const int lines = a.height();
    for (int y = 0; y < lines; ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y), pixelBytes) != 0)
            return false;
    }
    return true;
}

void maskBaselineInput(std::vector<float> &pixels, int dn, const ringdisplay::RowSpan *rows)
{
    for (int r = 0; r < dn; ++r) {
        for (int x = rows[r].c0; x <= rows[r].c1; ++x) {
            const auto index = static_cast<size_t>(x) * dn + r;
            pixels[index] = 0.0f;
            pixels[static_cast<size_t>(dn) * dn + index] = 0.0f;
        }
    }
}

void testPixelParity()
{
    using Range = RingImageWidget::Range;
    const auto inf = std::numeric_limits<float>::infinity();
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    const std::array<float, 12> values{0.0f, -0.0f, -2.0f, 4.0f, nan, inf, -inf,
        std::numeric_limits<float>::lowest(), std::numeric_limits<float>::max(),
        std::numeric_limits<float>::denorm_min(), .18f, -7.0f};
    const std::array<Range, 6> ranges{{{-2, 4}, {0, 1}, {4, 4}, {4, -2}, {nan, 4}, {-inf, inf}}};
    check(ringdisplay::renderFrame(nullptr, 1, 0, 1).isNull()
              && ringdisplay::renderFrame(values.data(), 0, 0, 1).isNull(),
          "renderFrame rejects null input and invalid size");
    check(ringdisplay::renderPair(nullptr, 1, 0, 1, 0, 1)[0].isNull()
              && ringdisplay::renderPair(values.data(), -1, 0, 1, 0, 1)[1].isNull(),
          "renderPair rejects null input and invalid size");

    QThreadPool aux;
    aux.setMaxThreadCount(1);
    for (const int dn : {1, 2, 33, 65, 257}) {
        const auto count = static_cast<size_t>(dn) * dn;
        std::vector<float> pixels(2 * count);
        auto mask = ringdisplay::buildMaskRows(dn, 1.0, dn * 0.38);
        const auto center = static_cast<size_t>(dn / 2) * dn + dn / 2;
        for (const bool constant : {true, false}) {
            for (size_t i = 0; i < pixels.size(); ++i)
                pixels[i] = constant ? 0.375f : values[i % values.size()];
            if (!constant) {
                pixels[center] = nan;
                pixels[count + center] = inf;
            }
            for (const auto *rows : {static_cast<const ringdisplay::RowSpan *>(nullptr),
                                     static_cast<const ringdisplay::RowSpan *>(mask.data())}) {
                auto reference = pixels;
                if (rows) maskBaselineInput(reference, dn, rows);
                for (size_t i = 0; i < ranges.size(); ++i) {
                    const auto r1 = ranges[i];
                    const auto r2 = ranges[(i + 1) % ranges.size()];
                    const auto first = baselineRenderFrame(reference.data(), dn, r1.lower, r1.upper);
                    const auto second = baselineRenderFrame(reference.data() + count, dn, r2.lower, r2.upper);
                    const auto pair = ringdisplay::renderPair(pixels.data(), dn,
                        r1.lower, r1.upper, r2.lower, r2.upper, rows, &aux);
                    check(imagesBitwiseEqual(first, pair[0]) && imagesBitwiseEqual(second, pair[1]),
                          "renderPair effective pixels match the baseline");
                    check(imagesBitwiseEqual(first, ringdisplay::renderFrame(pixels.data(), dn, r1.lower, r1.upper, rows))
                              && imagesBitwiseEqual(second, ringdisplay::renderFrame(
                                  pixels.data() + count, dn, r2.lower, r2.upper, rows)),
                          "renderFrame effective pixels match the baseline");
                }
            }
        }
    }
}

void testNoisyRenderPerformance()
{
    constexpr int dn = 3600;
    const auto count = static_cast<size_t>(dn) * dn;
    std::vector<float> pixels(2 * count);
    std::mt19937 rng(20261206);
    std::uniform_real_distribution<float> noise(-10.0f, 10.0f);
    for (auto& pixel : pixels) pixel = noise(rng);
    constexpr RingImageWidget::Range r1{-2.0, 3.0};
    constexpr RingImageWidget::Range r2{-1.0, 4.0};
    auto mask = std::make_shared<ImagingDisplayWindow::DisplayMask>();
    mask->nx = dn;
    mask->enabled = true;
    mask->spacingMm = 0.01;
    mask->radiusMm = 8.0;
    mask->rows = ringdisplay::buildMaskRows(dn, mask->spacingMm, mask->radiusMm);
    pixels[count / 2 + dn / 2] = std::numeric_limits<float>::quiet_NaN();

    QThreadPool aux;
    aux.setMaxThreadCount(1);
    for (const auto &displayMask : {std::shared_ptr<const ImagingDisplayWindow::DisplayMask>{},
                                   std::shared_ptr<const ImagingDisplayWindow::DisplayMask>{mask}}) {
        const auto render = [&] {
            return ImagingDisplayWindow::renderPair(pixels.data(), dn, r1.lower, r1.upper,
                                                    r2.lower, r2.upper, displayMask, &aux);
        };
        render(); // Warm the auxiliary thread and allocator before timing.
        auto reference = pixels;
        if (displayMask) maskBaselineInput(reference, dn, displayMask->rows.data());
        QElapsedTimer timer;
        timer.start();
        const auto first = baselineRenderFrame(reference.data(), dn, r1.lower, r1.upper);
        const auto second = baselineRenderFrame(reference.data() + count, dn, r2.lower, r2.upper);
        const double baselineMs = timer.nsecsElapsed() / 1.0e6;
        std::array<double, 5> times{};
        bool equal = true;
        for (auto &ms : times) {
            timer.restart();
            const auto pair = render();
            ms = timer.nsecsElapsed() / 1.0e6;
            const bool matches = imagesBitwiseEqual(pair[0], first) && imagesBitwiseEqual(pair[1], second);
            equal = equal && matches;
        }
        std::sort(times.begin(), times.end());
        std::printf("3600x3600x2 bipolar noise %s: baseline scalar pair %.2f ms, "
                    "renderPair median %.2f ms (min %.2f, max %.2f; n=5), bit-exact: %s\n",
                    displayMask ? "masked" : "unmasked", baselineMs, times[2], times.front(),
                    times.back(), equal ? "YES" : "NO");
        check(equal, "noisy dual-plane effective pixels match the baseline");
        check(times[2] < 80.0, "noisy dual-plane median render time is below 80 ms");
    }
}

QImage loadPng(const QString &path)
{
    QImage img(path);
    return img.convertToFormat(QImage::Format_ARGB32);
}

// capturePngWriter 落盘名含毫秒时间戳（<suffix>_<yyyyMMdd_HHmmss_zzz>_frame<seq>_
// <wl>nm.png，fb6370b 既有行为），用目录枚举按前缀定位本次产物。
QImage loadWriterPng(const QDir &d, const QString &prefix, int seq, const char *wl)
{
    const QString filter = QStringLiteral("%1_*_frame%2_%3nm.png")
                               .arg(prefix).arg(seq).arg(wl);
    const QStringList hits = d.entryList(QStringList{filter}, QDir::Files);
    if (hits.isEmpty()) return QImage();
    return loadPng(d.filePath(hits.first()));
}

class ViewSyncWindow : public ImagingDisplayWindow
{
public:
    RingImageWidget &first() const { return *m_img1; }
    RingImageWidget &second() const { return *m_img2; }
    RingColorBarWidget &firstBar() const { return *m_bar1; }
    RingColorBarWidget &secondBar() const { return *m_bar2; }
};

std::array<double, 7> viewState(const RingImageWidget &image)
{
    const QPointF center = image.viewCenter();
    const QRectF visible = image.visibleDataRect();
    return {image.viewZoom(), center.x(), center.y(),
            visible.x(), visible.y(), visible.width(), visible.height()};
}

void wheel(RingImageWidget &image, const QPointF &pos, int delta)
{
    QWheelEvent event(pos, image.mapToGlobal(pos), QPoint(), QPoint(0, delta),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&image, &event);
}

void mouse(RingImageWidget &image, QEvent::Type type, const QPointF &pos,
           Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, pos, image.mapToGlobal(pos), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&image, &event);
}

void drag(RingImageWidget &image, const QPointF &start, const QPointF &offset)
{
    mouse(image, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    mouse(image, QEvent::MouseMove, start + offset, Qt::NoButton, Qt::LeftButton);
    mouse(image, QEvent::MouseButtonRelease, start + offset, Qt::LeftButton, Qt::NoButton);
}

void editAxis(RingImageWidget &image, const QPointF &label, const QString &value)
{
    mouse(image, QEvent::MouseButtonDblClick, label, Qt::LeftButton, Qt::LeftButton);
    auto *editor = image.findChild<QLineEdit *>();
    check(editor != nullptr, "double-click opens the axis editor");
    if (!editor) return;
    editor->setText(value);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(editor, &enter);
    QCoreApplication::sendPostedEvents(editor, QEvent::DeferredDelete);
}

void chooseMenuAction(RingImageWidget &image, const QString &text,
                      bool checkable = false, bool checked = false)
{
    QTimer::singleShot(0, &image, [&] {
        auto *menu = image.findChild<QMenu *>();
        check(menu != nullptr, "context menu opens");
        if (!menu) return;
        for (auto *action : menu->actions()) {
            if (action->text() != text) continue;
            check(action->isCheckable() == checkable && action->isChecked() == checked,
                  "context action exposes the expected checked state");
            menu->setActiveAction(action);
            QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(menu, &enter);
            menu->close();
            return;
        }
        check(false, "context action exists");
        menu->close();
    });
    const QPoint pos = image.rect().center();
    QContextMenuEvent event(QContextMenuEvent::Mouse, pos, image.mapToGlobal(pos));
    QApplication::sendEvent(&image, &event);
}

void testViewSync(const std::shared_ptr<std::vector<float>> &frame, int size, double spacingMm)
{
    const int failuresBefore = g_failures;
    ViewSyncWindow window;
    auto &first = window.first();
    auto &second = window.second();
    const auto initialRange1 = window.range1();
    const auto initialRange2 = window.range2();
    const QPointF center(size / 2.0, size / 2.0);
    const auto secondPixels = frame->data() + static_cast<size_t>(size) * size;
    const auto img1 = ImagingDisplayWindow::renderFrame(frame->data(), size, 0, 500);
    const auto img2 = ImagingDisplayWindow::renderFrame(secondPixels, size, 0, 500);

    window.resize(720, 400);
    window.show();
    QApplication::processEvents();
    window.setGridGeometry(spacingMm, spacingMm * (size - 1));
    check(window.isViewSyncEnabled(), "view sync is enabled by default");

    int firstSignals = 0, secondSignals = 0;
    QObject::connect(&first, &RingImageWidget::viewChanged, &window,
                     [&](double zoom, const QPointF &point, const QSize &imageSize) {
        ++firstSignals;
        check(zoom == first.viewZoom() && point == first.viewCenter() && imageSize == first.image().size(),
              "532 nm signal contains the actual view state");
    });
    QObject::connect(&second, &RingImageWidget::viewChanged, &window, [&] { ++secondSignals; });

    const QPointF upperLeft(first.width() * 0.33, first.squareTop() + first.squareSide() * 0.27);
    const QPointF lowerRight(second.width() * 0.67, second.squareTop() + second.squareSide() * 0.70);
    first.setImage(img1);
    wheel(first, upperLeft, 120);
    check(first.viewZoom() > 1.0 && second.image().isNull() && second.viewZoom() == 1.0
              && second.visibleDataRect().isEmpty() && secondSignals == 0,
          "532 nm can zoom safely while 1064 nm has no image");
    second.setImage(img2);
    check(second.viewCenter() == center && second.viewZoom() == 1.0,
          "empty-image sync leaves the peer's first image centered");

    window.applyRingFrame(frame, size, 1, img1, img2);
    const auto full = viewState(first);
    const int signalsBeforeZoom = firstSignals;
    wheel(first, upperLeft, -120);
    check(firstSignals == signalsBeforeZoom && viewState(first) == full, "lower zoom limit is silent");
    wheel(first, upperLeft, 840);
    check(viewState(first) == viewState(second) && first.viewZoom() > 4.0
              && first.viewCenter() != center && firstSignals == signalsBeforeZoom + 1 && secondSignals == 0,
          "532 nm off-center wheel zoom matches the peer's zoom, center and visible rectangle");

    const double firstZoom = first.viewZoom();
    wheel(second, lowerRight, 120);
    check(first.viewZoom() > firstZoom && viewState(first) == viewState(second)
              && firstSignals == signalsBeforeZoom + 1 && secondSignals == 1,
          "1064 nm wheel syncs back without emitting from the peer");
    const QPointF beforeDrag = second.viewCenter();
    drag(second, lowerRight, QPointF(-18, -12));
    check(second.viewCenter() != beforeDrag && viewState(first) == viewState(second)
              && firstSignals == signalsBeforeZoom + 1 && secondSignals == 2,
          "1064 nm drag syncs back without emitting from the peer");

    const QRectF beforeX = first.visibleDataRect();
    const qreal rightTick = (first.width() + first.squareSide()) / 2.0 + 20.0;
    const QPointF xLabel(rightTick, first.squareTop() + first.squareSide() + 12);
    editAxis(first, xLabel, QString::number(ringdisplay::colToXmmF(
                 beforeX.right() - beforeX.width() / 4, size, spacingMm)));
    check(first.visibleDataRect().width() < beforeX.width() && viewState(first) == viewState(second)
              && firstSignals == signalsBeforeZoom + 2 && secondSignals == 2,
          "532 nm millimeter x-axis edit syncs to 1064 nm");

    const QRectF beforeY = second.visibleDataRect();
    const QPointF yLabel(12, second.squareTop());
    editAxis(second, yLabel, QString::number(ringdisplay::displayValueToYmmF(
                 size - 1 - (beforeY.top() + beforeY.height() / 4), size, spacingMm)));
    check(second.visibleDataRect().height() < beforeY.height() && viewState(first) == viewState(second)
              && firstSignals == signalsBeforeZoom + 2 && secondSignals == 3,
          "1064 nm millimeter y-axis edit syncs to 532 nm");
    const auto zoomed = viewState(first);
    editAxis(second, yLabel, QStringLiteral("nan"));
    check(viewState(second) == zoomed && secondSignals == 3, "invalid axis text leaves the view unchanged");

    window.applyRingFrame(std::make_shared<std::vector<float>>(*frame), size, 2, img1, img2);
    check(window.lastSeq() == 2 && viewState(first) == zoomed && viewState(second) == zoomed,
          "same-size frame retains the synchronized view");
    check(firstSignals == signalsBeforeZoom + 2 && secondSignals == 3, "new frame emits no user view signal");

    window.firstBar().rangeEdited(10, 500);
    const QImage firstBeforeRange = first.image();
    window.secondBar().rangeEdited(60, 200);
    check(window.range1().lower == 10 && window.range1().upper == 500 && first.image() == firstBeforeRange,
          "1064 nm manual range edit leaves 532 nm grayscale and range independent");
    const QImage secondBeforeRange = second.image();
    first.autoRangeRequested();
    check(window.range1().lower == 60 && window.range1().upper < 101
              && window.range2().lower == 60 && window.range2().upper == 200 && second.image() == secondBeforeRange,
          "532 nm auto range leaves 1064 nm grayscale and range independent");
    check(viewState(first) == zoomed && viewState(second) == zoomed, "color range edits preserve both views");

    QTemporaryDir dir;
    check(dir.isValid(), "zoomed PNG test directory");
    if (dir.isValid()) {
        const auto expected1 = baselineRenderPng(frame->data(), size, window.range1());
        const auto expected2 = baselineRenderPng(secondPixels, size, window.range2());
        check(window.saveWindowPngs(dir.path(), QStringLiteral("zoomed"), 2), "zoomed pair saves successfully");
        check(imagesBitwiseEqual(loadWriterPng(QDir(dir.path()), QStringLiteral("zoomed"), 2, "532"), expected1)
                  && imagesBitwiseEqual(loadWriterPng(QDir(dir.path()), QStringLiteral("zoomed"), 2, "1064"), expected2),
              "zoomed window exports a full 1600x1600 pair with baseline pixels");
        const auto capture = window.capturePngRender(2);
        check(static_cast<bool>(capture), "zoomed terminal render capture exists");
        if (capture) {
            const auto rendered = capture.render(nullptr);
            check(imagesBitwiseEqual(rendered[0], expected1) && imagesBitwiseEqual(rendered[1], expected2),
                  "zoomed terminal capture renders the same full-field pair");
        }
    }

    chooseMenuAction(first, QStringLiteral("同步视图缩放"), true, true);
    check(!window.isViewSyncEnabled(), "532 nm menu disables the shared sync");
    wheel(first, upperLeft, 120);
    const auto unlinkedZoom = viewState(first);
    drag(first, upperLeft, QPointF(-12, -9));
    check(viewState(first) != unlinkedZoom && viewState(second) == zoomed,
          "wheel and drag are local when sync is disabled");
    chooseMenuAction(first, QStringLiteral("还原视图"));
    check(viewState(first) == full && viewState(second) == zoomed, "disabled sync resets only the menu origin");
    chooseMenuAction(second, QStringLiteral("同步视图缩放"), true, false);
    check(window.isViewSyncEnabled() && viewState(first) == zoomed && viewState(second) == zoomed,
          "reenabling from 1064 nm immediately copies the triggering view");
    chooseMenuAction(second, QStringLiteral("还原视图"));
    check(viewState(first) == full && viewState(second) == full, "enabled sync resets both wavelengths");
    window.setViewSyncEnabled(false);
    wheel(first, upperLeft, 120);
    window.setViewSyncEnabled(true);
    check(first.viewZoom() > 1.0 && viewState(first) == viewState(second), "public toggle copies the primary view");

    const int newSize = size * 2;
    QImage newImage(newSize, newSize, QImage::Format_Grayscale8);
    newImage.fill(0);
    auto newFrame = std::make_shared<std::vector<float>>(2 * newSize * newSize, 0.0f);
    window.applyRingFrame(newFrame, newSize, 3, newImage, newImage);
    check(viewState(first) == viewState(second) && first.viewZoom() == 1.0
              && first.viewCenter() == QPointF(newSize / 2.0, newSize / 2.0)
              && first.visibleDataRect() == QRectF(0, 0, newSize, newSize),
          "new-size frame resets both views to full field");
    window.firstBar().rangeEdited(initialRange1.lower, initialRange1.upper);
    window.secondBar().rangeEdited(initialRange2.lower, initialRange2.upper);
    if (g_failures == failuresBefore)
        std::puts("PASS dual wavelength wheel, drag, x/y edits, menu toggle/reset, frame changes, independent color ranges and full-field PNG");
}

void testViewSyncBounds()
{
    const int failuresBefore = g_failures;
    RingImageWidget image;
    int changedCount = 0;
    QObject::connect(&image, &RingImageWidget::viewChanged, &image, [&] { ++changedCount; });
    image.setImage(QImage());
    image.syncViewFrom(4.0, QPointF(13.0, 18.0));
    QImage pixels(80, 40, QImage::Format_Grayscale8);
    pixels.fill(0);
    image.setImage(pixels);
    check(image.viewCenter() == QPointF(40.0, 20.0) && image.viewZoom() == 1.0,
          "empty image never consumes the first-image initialization");
    image.syncViewFrom(4.0, QPointF(15.0, 10.0), QSize(40, 20));
    check(image.viewZoom() == 4.0 && image.viewCenter() == QPointF(30.0, 20.0),
          "mismatched image sizes map the center proportionally");
    image.syncViewFrom(4.0, QPointF(30.0, 20.0), QSize(0, 20));
    const auto mapped = viewState(image);
    check(mapped[1] == 30.0 && mapped[2] == 20.0, "zero-size source uses local coordinates safely");
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    image.syncViewFrom(nan, QPointF(40.0, 20.0));
    image.syncViewFrom(inf, QPointF(40.0, 20.0));
    image.syncViewFrom(2.0, QPointF(nan, 20.0));
    image.syncViewFrom(2.0, QPointF(40.0, -inf), QSize(40, 20));
    check(viewState(image) == mapped, "nonfinite zoom and center coordinates are ignored");

    const auto largest = std::numeric_limits<double>::max();
    image.syncViewFrom(100.0, QPointF(-largest, largest), QSize(40, 20));
    check(image.viewZoom() == 64.0 && image.viewCenter() == QPointF(80.0 / 128, 40.0 - 40.0 / 128),
          "finite out-of-range zoom and mapped center clamp at the upper limit");
    const auto maxZoom = viewState(image);
    wheel(image, QPointF(70, 30), 120);
    check(viewState(image) == maxZoom && changedCount == 0, "saturated wheel and programmatic sync emit no view signal");
    image.syncViewFrom(-1.0, QPointF(11.0, 15.0));
    check(image.viewZoom() == 1.0 && image.viewCenter() == QPointF(40.0, 20.0) && changedCount == 0,
          "lower zoom bound centers a full-image view without an emission");
    if (g_failures == failuresBefore)
        std::puts("PASS empty image, proportional mapping, finite-value guards and zoom bounds");
}

}  // namespace

int main(int argc, char **argv)
{
    QApplication app(argc, argv);

    const int n = 32;                       // 小网格（快），掩膜几何非平凡
    const double spacingMm = 1.0;           // fov = 31mm
    const double fovMm = spacingMm * (n - 1);
    const double radiusMm = 8.0;

    // 合成数据：确定伪随机 + 一个 NaN（isfinite 路径两侧一致）
    auto frame = std::make_shared<std::vector<float>>(static_cast<size_t>(n) * n * 2);
    for (int x = 0; x < n; ++x)
        for (int r = 0; r < n; ++r) {
            const size_t i = static_cast<size_t>(x) * n + r;
            (*frame)[i] = 60.0f + 40.0f * static_cast<float>(
                std::fmod(0.37 * x + 0.53 * r, 1.0));
            (*frame)[static_cast<size_t>(n) * n + i] = 120.0f - 30.0f * static_cast<float>(
                std::fmod(0.61 * x + 0.29 * r, 1.0));
        }
    (*frame)[static_cast<size_t>(n / 2) * n + n / 2] = std::nanf("");

    const RingImageWidget::Range range{0.0, 500.0};
    const auto maskRows = ringdisplay::buildMaskRows(n, spacingMm, radiusMm);

    // ── 1) renderFrame 默认恒等：无掩膜参数 / 掩膜关闭 / LUT 尺寸失配 → 与基线逐位一致
    {
        const QImage got1 = ImagingDisplayWindow::renderFrame(frame->data(), n,
                                                              range.lower, range.upper);
        const QImage base = baselineRenderFrame(frame->data(), n,
                                                range.lower, range.upper);
        check(imagesBitwiseEqual(got1, base), "renderFrame 无掩膜参数与基线逐位一致");

        auto offMask = std::make_shared<ImagingDisplayWindow::DisplayMask>();
        offMask->nx = n;
        offMask->spacingMm = spacingMm;
        offMask->enabled = false;
        offMask->radiusMm = radiusMm;
        offMask->rows = maskRows;
        const QImage got2 = ImagingDisplayWindow::renderFrame(frame->data(), n,
                                                              range.lower, range.upper, offMask);
        check(imagesBitwiseEqual(got2, base), "renderFrame 掩膜关闭与基线逐位一致");

        auto staleMask = std::make_shared<ImagingDisplayWindow::DisplayMask>(*offMask);
        staleMask->enabled = true;
        staleMask->nx = n + 1;   // LUT 与该帧尺寸失配 → 回退不掩
        const QImage got3 = ImagingDisplayWindow::renderFrame(frame->data(), n,
                                                              range.lower, range.upper, staleMask);
        check(imagesBitwiseEqual(got3, base), "LUT 尺寸失配回退与基线逐位一致");

        auto emptySpacing = std::make_shared<ImagingDisplayWindow::DisplayMask>(*offMask);
        emptySpacing->enabled = true;
        emptySpacing->spacingMm = 0.0;   // spacing 未注入 → 回退不掩
        emptySpacing->rows.clear();
        const QImage got4 = ImagingDisplayWindow::renderFrame(frame->data(), n,
                                                              range.lower, range.upper, emptySpacing);
        check(imagesBitwiseEqual(got4, base), "spacing 未注入回退与基线逐位一致");
    }

    // ── 2) renderFrame 掩膜断言：掩膜内=0、掩膜外与基线逐位一致
    {
        auto onMask = std::make_shared<ImagingDisplayWindow::DisplayMask>();
        onMask->nx = n;
        onMask->spacingMm = spacingMm;
        onMask->enabled = true;
        onMask->radiusMm = radiusMm;
        onMask->rows = maskRows;
        const QImage got = ImagingDisplayWindow::renderFrame(frame->data(), n,
                                                             range.lower, range.upper, onMask);
        const QImage base = baselineRenderFrame(frame->data(), n,
                                                range.lower, range.upper);
        check(got.size() == base.size(), "掩膜渲染尺寸一致");
        int maskedCount = 0;
        bool insideZero = true, outsideEqual = true;
        for (int x = 0; x < n; ++x) {
            for (int r = 0; r < n; ++r) {
                const uchar g = got.scanLine(r)[x];
                const uchar gb = base.scanLine(r)[x];
                if (ringdisplay::isPixelMasked(x, r, n, spacingMm, radiusMm)) {
                    ++maskedCount;
                    // v=0 经 [0,500] 色标 → t=0 → 字节 0
                    if (g != 0) insideZero = false;
                } else if (g != gb) {
                    outsideEqual = false;
                }
            }
        }
        check(maskedCount > 0, "存在被掩像素");
        check(insideZero, "掩膜内字节=0（环内置零）");
        check(outsideEqual, "掩膜外与基线逐位一致（环外不变）");
        check(maskedCount < n * n, "掩膜未覆盖全图（环外存在）");
    }

    // ── 3) PNG 写入器（capturePngWriter）：关闭=基线逐位一致；开启=环内块 0/环外不变
    {
        QTemporaryDir dir;
        check(dir.isValid(), "临时目录有效");
        ImagingDisplayWindow win;
        const QImage img1 = ImagingDisplayWindow::renderFrame(frame->data(), n,
                                                              range.lower, range.upper);
        const QImage img2 = ImagingDisplayWindow::renderFrame(
            frame->data() + static_cast<size_t>(n) * n, n, range.lower, range.upper);
        win.applyRingFrame(frame, n, 1, img1, img2);
        win.setGridGeometry(spacingMm, fovMm);
        win.setDisplayMask(false, radiusMm);

        const auto writerOff = win.capturePngWriter(1);
        check(static_cast<bool>(writerOff), "掩膜关闭 PNG writer 有效");
        check(writerOff(dir.path(), QStringLiteral("off")), "掩膜关闭 PNG 保存成功");
        const QDir outDir(dir.path());
        const QImage pngOff1 = loadWriterPng(outDir, QStringLiteral("off"), 1, "532");
        const QImage pngOff2 = loadWriterPng(outDir, QStringLiteral("off"), 1, "1064");
        const QImage expOff1 = baselineRenderPng(frame->data(), n, range);
        const QImage expOff2 = baselineRenderPng(
            frame->data() + static_cast<size_t>(n) * n, n, range);
        check(imagesBitwiseEqual(pngOff1, expOff1), "PNG(关) wl1 与基线逐位一致");
        check(imagesBitwiseEqual(pngOff2, expOff2), "PNG(关) wl2 与基线逐位一致");

        // 掩膜开启：环内块全掩 → 输出 0；环外块与关闭掩膜输出逐位一致；
        // 整图与 expectedMaskedRenderPng 逐位一致
        win.setDisplayMask(true, radiusMm);
        const auto writerOn = win.capturePngWriter(2);
        check(static_cast<bool>(writerOn), "掩膜开启 PNG writer 有效");
        check(writerOn(dir.path(), QStringLiteral("on")), "掩膜开启 PNG 保存成功");
        const QImage pngOn1 = loadWriterPng(outDir, QStringLiteral("on"), 2, "532");
        const QImage expOn1 = expectedMaskedRenderPng(frame->data(), n, range, maskRows);
        check(imagesBitwiseEqual(pngOn1, expOn1), "PNG(开) wl1 与预期逐位一致");

        // 区域断言：全掩块黑、全非掩块与 off 相同（降采样块级）
        const int kOut = 1600;
        int fullMaskedBlocks = 0, fullOutsideBlocks = 0;
        bool insideBlack = true, outsideSame = true;
        for (int y = 0; y < kOut; ++y) {
            const int sy0 = y * n / kOut;
            const int sy1 = std::max(sy0 + 1, (y + 1) * n / kOut);
            for (int x = 0; x < kOut; ++x) {
                const int sx0 = x * n / kOut;
                const int sx1 = std::max(sx0 + 1, (x + 1) * n / kOut);
                bool allMasked = true, noneMasked = true;
                for (int sx = sx0; sx < sx1; ++sx)
                    for (int sy = sy0; sy < sy1; ++sy) {
                        if (ringdisplay::isPixelMasked(sx, sy, n, spacingMm, radiusMm))
                            noneMasked = false;
                        else
                            allMasked = false;
                    }
                const QRgb on = pngOn1.pixel(x, y);
                const QRgb off = pngOff1.pixel(x, y);
                if (allMasked) {
                    ++fullMaskedBlocks;
                    if (qGray(on) != 0) insideBlack = false;
                } else if (noneMasked) {
                    ++fullOutsideBlocks;
                    if (on != off) outsideSame = false;
                }
            }
        }
        check(fullMaskedBlocks > 0, "存在全掩块");
        check(fullOutsideBlocks > 0, "存在全非掩块");
        check(insideBlack, "环内块全掩 → 输出 0");
        check(outsideSame, "环外块与掩膜关闭输出逐位一致");
    }

    // Final jobs retain their own wavelength pixels after the caller moves
    // on, and write exactly one named pair to the bound round directory.
    {
        QTemporaryDir root(QDir::currentPath() + "/final-png-XXXXXX");
        check(root.isValid(), "final PNG fixture directory");
        const RingImageWidget::Range range{0.0, 1.0};
        auto a = std::make_shared<std::vector<float>>(std::initializer_list<float>{.25f, .50f});
        auto b = std::make_shared<std::vector<float>>(std::initializer_list<float>{.75f, 1.f});
        const auto writeA = ImagingDisplayWindow::makePngWriter(a, 1, range, range, {}, "_session1_round1_frame7");
        const auto writeB = ImagingDisplayWindow::makePngWriter(b, 1, range, range, {}, "_session1_round2_frame8");
        a.reset(); b.reset();
        const auto dirA = root.filePath("A/recon_png"), dirB = root.filePath("B/recon_png");
        check(QDir().mkpath(dirA) && QDir().mkpath(dirB) && writeB(dirB, "final") && writeA(dirA, "final"),
              "both terminal jobs write successfully in reverse order");
        for (const auto &dir : {dirA, dirB}) {
            const bool isA = dir == dirA;
            const QDir folder(dir);
            check(folder.entryList({"*.png"}, QDir::Files).size() == 2, "one pair per round directory");
            const auto tag = isA ? "_session1_round1_frame7_" : "_session1_round2_frame8_";
            for (const auto wavelength : {"532", "1064"}) {
                const auto hits = folder.entryList({QString("final_*%1%2nm.png").arg(tag, wavelength)}, QDir::Files);
                const auto image = hits.size() == 1 ? QImage(folder.filePath(hits.first())) : QImage{};
                const int expected = QByteArray(wavelength) == "532" ? (isA ? 64 : 191) : (isA ? 128 : 255);
                check(image.size() == QSize(1600, 1600) && qGray(image.pixel(1200, 900)) == expected,
                      "final PNG pixels, wavelength and directory belong to the same round");
            }
        }
    }

    {
        QTemporaryDir root;
        QImage image(8, 8, QImage::Format_ARGB32);
        image.fill(Qt::white);
        const ImagingDisplayWindow::PngPair pair{image, image};
        const auto first = root.filePath("532nm.png");
        const auto missingSecondParent = root.filePath("missing/1064nm.png");
        const auto result = ImagingDisplayWindow::commitPngPair(pair, first, missingSecondParent);
        check(result.status == QStringLiteral("second_png_failed") && !QFileInfo::exists(first),
              "second side failure leaves no apparently successful first PNG");
    }
    testPixelParity();
    testNoisyRenderPerformance();
    testViewSync(frame, n, spacingMm);
    testViewSyncBounds();
    if (g_failures == 0) {
        std::printf("ring_display_render_test: PASS\n");
        return 0;
    }
    std::printf("ring_display_render_test: %d FAILURES\n", g_failures);
    return 1;
}
