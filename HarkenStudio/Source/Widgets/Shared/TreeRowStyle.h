
#pragma once

#include <QStyledItemDelegate>
#include <Qt>
#include <functional>
#include <optional>

class QAbstractItemModel;
class QPainter;
class QRect;
class QString;
class QTreeWidgetItem;

namespace harken::studio { class InlineRenameEdit; }

namespace harken::studio::TreeRowStyle {

constexpr int kBucketRole = Qt::UserRole + 1;
enum class AuditionMarker { None, Following, Locked };

QTreeWidgetItem* makeFolderRow(const QString& text);
QTreeWidgetItem* makeBucketRow(const QString& folderKey);

void paintDropHighlight(QPainter* p, const QRect& rowRect);
void paintItemContents(QPainter* p, const QStyleOptionViewItem& option,
                       AuditionMarker marker = AuditionMarker::None, bool markerHovered = false);

void paintBranches(QPainter* painter, const QRect& rect, const QModelIndex& index,
                   const QAbstractItemModel* model, int indentation, bool expanded,
                   bool rootIsDecorated = false);

// Owns the item-row icon/text layout so the icon→title gap is an explicit
// constant shared with paintBucketRow — the default CE_ItemViewItem layout
// injects a style-driven margin that QSS cannot reach. Backgrounds still go
// through the style, so QSS hover/selected rules keep applying.
class ItemRowDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    using RenameEditorFactory = std::function<InlineRenameEdit*(QWidget*, const QModelIndex&)>;
    void setRenameEditorFactory(RenameEditorFactory factory);
    using AuditionMarkerProvider = std::function<AuditionMarker(const QModelIndex&)>;
    void setAuditionMarkerProvider(AuditionMarkerProvider provider);
    std::optional<QPoint> setAuditionMarkerPointer(std::optional<QPoint> position);
    std::optional<QPoint> auditionMarkerPointer() const { return auditionMarkerPointer_; }
    QRect auditionMarkerRect(const QStyleOptionViewItem& option, const QModelIndex& index) const;

    void paint(QPainter* p, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option,
                           const QModelIndex& index) const override;
    void setEditorData(QWidget* editor, const QModelIndex& index) const override;
    void setModelData(QWidget* editor, QAbstractItemModel* model,
                       const QModelIndex& index) const override;
    void updateEditorGeometry(QWidget* editor, const QStyleOptionViewItem& option,
                               const QModelIndex& index) const override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    RenameEditorFactory renameEditorFactory_;
    AuditionMarkerProvider auditionMarker_;
    std::optional<QPoint> auditionMarkerPointer_;
};

}
