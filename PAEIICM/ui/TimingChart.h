#pragma once
#include "Paf8Protocol.h"
#include <QWidget>
#include <optional>

class QLabel;

class TimingChart final : public QWidget
{
    bool dark_ = false;
  public:
    void setDarkTheme(bool dark);
    enum class Mode { Standalone, Integrated };
    explicit TimingChart(QWidget *parent = nullptr, Mode mode = Mode::Standalone);
    int channelForRow(int row) const;
    QString rowName(int row) const;
    QColor channelColor(int g) const;
    void setPlan(const std::optional<paf8::Compiled> &plan);
    uint64_t windowStart() const { return start_; }
    uint64_t windowSpan() const { return span_; }
    struct PaintStats
    {
        int drawCallCount = 0, bandRectCount = 0, lineCount = 0;
    };
    PaintStats lastPaintStats() const { return stats_; }
    QString hoverText() const;
    void jumpOverview();
    void jumpFirstCycle();
    void jumpWarmupBoundary();
    QRect plotRect() const;
    QRect rowGeometry(int row) const;
    // Leading edges in the visible interval, limited to the first 4096.
    std::vector<uint64_t> visibleEdges(int slot) const;

  protected:
    void leaveEvent(QEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void paintEvent(QPaintEvent *) override;

  private:
    friend struct ChartTestAccess;
    const Mode mode_;
    PaintStats stats_;
    std::optional<int> hoverPx_;
    uint64_t tickAt(int px, int width) const;
    void overview();
    void endDrag();
    void setWindow(uint64_t start, uint64_t span);
    uint64_t limit() const;
    uint64_t firstEdge(int slot, uint64_t tick) const;

    std::optional<paf8::Compiled> plan_;
    uint64_t start_ = 0, span_ = 1;
    bool dragging_ = false;
    double dragStartX_ = 0;
    uint64_t dragStartTick_ = 0;
    QLabel *hint_;
};
