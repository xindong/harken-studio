#pragma once

#include "NodeContentInfo.h"

#include <QGraphicsObject>
#include <QSizeF>
#include <QString>
#include <QUuid>

#include <memory>
#include <optional>

class QGraphicsProxyWidget;

namespace harken::studio {

class NodeContentEditor;
class PropertyEditSession;
struct NodeWaveform;
struct WaveformPeakData;

// The fields of one object, edited in place like on a node in Signal Chain Mode.
class RouteFieldArea final : public QGraphicsObject
{
    Q_OBJECT

public:
    // A panel lies to the left of its object, level with its middle, and is linked to the whole edge of it.
    // The fields on a Bus card lie below their position.
    enum class Place { Panel, BusCard };

    RouteFieldArea(const QUuid& object, Place place, NodeContentFields shown);
    ~RouteFieldArea() override;

    // Room for the panel of any object.
    static QSizeF panelRoom();
    static bool hasFields(const QUuid& object, NodeContentFields shown);

    const QUuid& object() const { return object_; }
    // In the canvas's own pixels, empty when there is nothing to show.
    QSizeF size() const { return size_; }

    // Where the object of a panel is, in the canvas's own pixels.
    void setObjectRect(const QRectF& rect);
    void setShownFields(NodeContentFields fields);
    void refresh();
    void refreshMetrics();

    bool isEditing() const;
    void finishEditing(bool committed);
    bool beginValueEditingAt(const QPointF& scenePosition);
    std::optional<NodeContentField> fieldAt(const QPointF& scenePosition) const;

    QRectF boundingRect() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

signals:
    void editBegan();
    void editingClosed();
    void sizeChanged();

protected:
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;

private:
    void beginEdit(NodeContentField field);
    void finishEdit(bool committed);
    void updateSize();
    QRectF body() const;
    QRectF waveformRect() const;

    QUuid object_;
    Place place_;
    NodeContentFields shown_;
    NodeContentInfo info_;
    std::unique_ptr<NodeWaveform> waveform_;
    std::shared_ptr<const WaveformPeakData> peaks_;
    QGraphicsProxyWidget* proxy_ = nullptr;
    NodeContentEditor* editor_ = nullptr;
    std::unique_ptr<PropertyEditSession> session_;
    QSizeF size_;
    qreal objectHeight_ = 0;
};

}
