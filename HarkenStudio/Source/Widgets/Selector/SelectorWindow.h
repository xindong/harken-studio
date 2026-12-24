
#pragma once

#include "Core/BaseDialog.h"
#include "Core/ProjectTypes.h"
#include "Widgets/Shared/RefDomain.h"

#include <Qt>
#include <QHash>
#include <QPointer>
#include <QRect>
#include <QStringList>
#include <QTimer>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QLineEdit;
class QLabel;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace harken::studio {

constexpr int kRoleRefId      = Qt::UserRole;
constexpr int kRoleSelectable = Qt::UserRole + 2;
constexpr int kRoleSearchPath = Qt::UserRole + 3;
constexpr int kRoleFolderPath = Qt::UserRole + 4;

struct SelectorCreationRequest
{
    ProjectItem::Type type = ProjectItem::Type::None;
    QString suggestedName;
    std::function<QString(const QString& folderPath, const QString& name)> onCreate;
};

struct SelectorRequest
{
    QString title;
    RefDomain domain = RefDomain::ProjectObject;
    ProjectItem::Type filterType = ProjectItem::Type::Bus;
    std::vector<ProjectItem::Type> filterTypes;
    QStringList bucketFolders;
    QUuid directChildParentGuid;
    std::optional<RefId> currentRef;
    // None is listed only when this is set; a non-empty result says why it cannot be chosen.
    std::function<QString()> noneError;
    std::function<bool(const RefId&)> isSelectable;
    std::function<QString(const RefId&)> selectionError;
    std::function<void(const RefId&)> onSelected;
    std::function<Qt::CheckState(const RefId&)> checkState;
    std::function<bool(const RefId&)> canToggle;
    std::function<void(const RefId&, bool)> onToggled;
    std::optional<SelectorCreationRequest> creation;
};

class SelectorWindow : public BaseDialog
{
    Q_OBJECT

public:
    static SelectorWindow* open(const SelectorRequest& request, QWidget* anchor = nullptr,
                                std::optional<QRect> globalAnchorRect = std::nullopt);
    static void dismiss(QWidget* anchor = nullptr);
    static void refresh(QWidget* anchor = nullptr);

    void accept() override;

protected:
    bool event(QEvent* e) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    SelectorWindow();
    void positionAtAnchor();
    void applyRequest(const SelectorRequest& request);
    void rebuildTree(bool preserveState = false);
    void refreshSwitches();
    void applySearchFilter(const QString& text);
    void notifyItem(QTreeWidgetItem* item);
    void rebuildLocations(bool preserveState);
    QString creationError() const;
    void refreshCreationValidation();

    SelectorRequest request_;
    QPointer<QWidget> anchor_;
    QRect globalAnchorRect_;
    QMetaObject::Connection anchorDestroyed_;
    std::unique_ptr<QObject> changeSubscription_;
    QTimer refreshTimer_;
    std::optional<RefId> lastNotifiedRef_;
    QLineEdit* searchBox_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QWidget* creationForm_ = nullptr;
    QLineEdit* nameEdit_ = nullptr;
    QLabel* creationError_ = nullptr;
    QPushButton* createButton_ = nullptr;
    QHash<QTreeWidgetItem*, const PhysicalFolder*> locationFolders_;
    QString creationProjectId_;
    bool creating_ = false;

    static SelectorWindow* s_instance;
};

}
