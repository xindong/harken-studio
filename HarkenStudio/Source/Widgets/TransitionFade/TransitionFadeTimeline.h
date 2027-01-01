#pragma once

#include "TransitionFadePath.h"
#include "TransitionRuleEditing.h"

#include "Widgets/Common/TimeAxis.h"

#include <QWidget>

#include <memory>
#include <optional>
#include <utility>

namespace harken::studio {

struct ThemeSnapshot;
struct WaveformPeakData;

class TransitionFadeTimeline final : public QWidget
{
    Q_OBJECT

public:
    explicit TransitionFadeTimeline(QWidget* parent = nullptr);

    void setPreview(const TransitionPreview& preview);
    void finishGesture(bool commit);
    void fitView();
    void setViewStart(double seconds);
    void zoomBy(double factor);
    double viewStart() const { return viewStart_; }
    double viewSpan() const { return viewSpan_; }
    double contentStart() const;
    double contentEnd() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void viewChanged();
    void fadePreviewed(harken::studio::TransitionFadeSide side, const harken::studio::TransitionFadeDef& fade);
    void fadeCommitted(harken::studio::TransitionFadeSide side, const harken::studio::TransitionFadeDef& fade);
    void gestureFinished();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    using Side = TransitionFadeSide;
    enum class Part : uint8_t { None = 0, Start, End, Handle1, Handle2, Curve };
    struct Hit
    {
        Side side = Side::Out;
        Part part = Part::None;

        explicit operator bool() const { return part != Part::None; }
        bool operator==(const Hit&) const = default;
    };

    TransitionField<TransitionFadeDef>& field(Side side);
    const TransitionField<TransitionFadeDef>& field(Side side) const;
    const TransitionFadeDef& fade(Side side) const { return field(side).value; }
    const TransitionPreviewLane& lane(Side side) const;
    bool edgePlays(Side side) const;
    QColor edgeColor(const ThemeSnapshot& theme, Side side) const;
    std::pair<double, double> edgeSpan(Side side) const;
    QRect rulerRect() const;
    QRect plotRect() const;
    QRect laneRect(Side side) const;
    QRect titleRect(Side side) const;
    QRect contentRect(Side side) const;
    QRectF curveRect(Side side) const;
    double xAt(double seconds) const;
    double secondsAt(double x) const;
    QRectF spanRect(Side side, double from, double to) const;
    QPointF gainPoint(Side side, double seconds, double gain) const;
    QPointF curvePoint(Side side, float x, float progress) const;
    QPointF partPoint(Hit target) const;
    static Qt::Corner handleCorner(Hit target);
    QRectF handleRect(Hit target) const;
    QPointF knobPoint(Hit target) const;
    QPainterPath curvePath(Side side) const;
    bool singleSegment(Side side) const;
    bool showsHandles(Side side) const;
    std::optional<Side> laneAt(const QPoint& position) const;
    Hit hitTest(const QPoint& position) const;
    std::optional<double> snapTarget(Side side, double seconds) const;
    void beginDrag(Hit hit, const QMouseEvent& event);
    void dragTo(const QPointF& position, Qt::KeyboardModifiers modifiers);
    void applyFade(Side side, const TransitionFadeDef& fade);
    void setView(double start, double span);
    void updateHover(const QPoint& position);
    QString toolTipAt(const QPoint& position) const;
    void loadWaveforms();
    void paintRuler(QPainter& painter, const ThemeSnapshot& theme, TimeAxisTicks ticks) const;
    void paintLane(QPainter& painter, const ThemeSnapshot& theme, const TimeAxisTicks& ticks, Side side) const;
    void paintTitle(QPainter& painter, const ThemeSnapshot& theme, Side side) const;
    void paintContent(QPainter& painter, const ThemeSnapshot& theme, Side side) const;
    void paintEdge(QPainter& painter, const ThemeSnapshot& theme, Side side) const;
    void paintWaveform(QPainter& painter, const ThemeSnapshot& theme, Side side) const;
    void paintHandles(QPainter& painter, const ThemeSnapshot& theme, Side side) const;
    void paintFade(QPainter& painter, const ThemeSnapshot& theme, Side side) const;

    TransitionPreview preview_;
    std::shared_ptr<const WaveformPeakData> sourceWaveform_;
    std::shared_ptr<const WaveformPeakData> targetWaveform_;
    double viewStart_ = -1.0;
    double viewSpan_ = 2.0;
    std::optional<Side> selected_;
    Hit hovered_;
    Hit active_;
    TransitionFadeDef initial_;
    QPointF dragOrigin_;
    double bodyParameter_ = 0.5;
    double grabOffset_ = 0.0;
    bool moving_ = false;
    std::optional<double> panOrigin_;
};

}
