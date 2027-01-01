#include "ActionManager.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "UndoCommands.h"
#include "Core/Components/VMixNode.h"
#include "Core/Components/VSelection.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/PlatformContextService.h"
#include "Core/ThemeManager.h"
#include "Widgets/Blueprint/BlueprintCanvasWidget.h"
#include "Widgets/Blueprint/BlueprintPanel.h"
#include "Widgets/Blueprint/RouteCanvasWidget.h"
#include "Widgets/Blueprint/RouteFieldArea.h"
#include "Widgets/Shared/ProjectItemMime.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>

#include <memory>

namespace {

using namespace harken::studio;
using T = ProjectItemType;

class RouteCanvasTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        if (manager.isProjectOpen()) manager.closeProject();
        UndoRedoManager::instance().clear();
        PlatformContextService::instance().setStorageForTesting(std::make_unique<MemorySettingsStorage>());
        ASSERT_TRUE(directory.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("RouteCanvasProject");
        config.location = directory.path();
        config.platforms = {{QUuid::createUuid(), QStringLiteral("Windows"), BasePlatform::Windows}};
        ASSERT_TRUE(manager.createProject(config));
        auto* master = manager.getMasterBusItem();
        effects = manager.createItem(master, QStringLiteral("Effects"), T::Bus);
        reverb = manager.createItem(master, QStringLiteral("Reverb"), T::Bus);
        first = manager.createItem(nullptr, QStringLiteral("First"), T::Layer);
        child = manager.createItem(first, QStringLiteral("Child"), T::Container);
        second = manager.createItem(nullptr, QStringLiteral("Second"), T::Layer);
        ASSERT_TRUE(effects && reverb && first && child && second);
        UndoRedoManager::instance().clear();

        panel = std::make_unique<BlueprintPanel>();
        panel->setMode(BlueprintPanel::Mode::Route);
        panel->resize(1600, 900);
        panel->show();
        QApplication::processEvents();
    }

    void TearDown() override
    {
        panel.reset();
        // setMode persists the selection for every subsequent Blueprint panel.
        QSettings settings;
        if (originalMode.isValid())
            settings.setValue(QStringLiteral("Blueprint/Mode"), originalMode);
        else
            settings.remove(QStringLiteral("Blueprint/Mode"));
        if (manager.isProjectOpen()) manager.closeProject();
        UndoRedoManager::instance().clear();
    }

    RouteCanvasWidget& canvas() const { return *panel->routeCanvas(); }
    const RouteLayout& layout() const { return canvas().view().layout; }
    size_t at(const ProjectItem* item) const { return *canvas().view().model.find(item->guid()); }
    bool shows(const ProjectItem* item) const { return canvas().view().listing.shows(at(item)); }

    QPoint position(const QPointF& point) const
    {
        return canvas().mapFromScene(point / ThemeManager::instance().snapshot()->uiScale);
    }
    QPoint name(const ProjectItem* item) const { return position(routeParts(canvas().view(), at(item)).name.center()); }
    QPoint arrow(const ProjectItem* item) const { return position(routeParts(canvas().view(), at(item)).arrow.center()); }
    QPoint output(const ProjectItem* item) const { return position(layout().row(at(item))->port); }
    QPoint input(const ProjectItem* bus) const { return position(layout().bus(at(bus))->input); }
    QPoint emptySpace() const { return canvas().viewport()->rect().bottomRight() - QPoint(20, 20); }

    // The fields next to the selected object.
    const RouteFieldArea* fields() const
    {
        for (const auto* item : canvas().items())
            if (const auto* area = dynamic_cast<const RouteFieldArea*>(item); area && area->isVisible()) return area;
        return nullptr;
    }

    void mouse(QEvent::Type type, const QPoint& point, Qt::KeyboardModifiers modifiers)
    {
        auto* viewport = canvas().viewport();
        QMouseEvent event(type, point, viewport->mapToGlobal(point),
            type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
            type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, modifiers);
        QApplication::sendEvent(viewport, &event);
    }

    void drag(const QPoint& from, const QPoint& to, Qt::KeyboardModifiers modifiers = {})
    {
        mouse(QEvent::MouseButtonPress, from, modifiers);
        if (from != to) mouse(QEvent::MouseMove, to, modifiers);
        mouse(QEvent::MouseButtonRelease, to, modifiers);
        QApplication::processEvents();
    }

    void click(const QPoint& point, Qt::KeyboardModifiers modifiers = {}) { drag(point, point, modifiers); }

    bool drop(ProjectItem* item, const QPoint& point)
    {
        QMimeData mime;
        ProjectItemMime::writeGuids(&mime, {item->guid()});
        QDragEnterEvent enter(point, Qt::MoveAction, &mime, Qt::LeftButton, {});
        QApplication::sendEvent(canvas().viewport(), &enter);
        QDropEvent event(point, Qt::MoveAction, &mime, Qt::LeftButton, {});
        QApplication::sendEvent(canvas().viewport(), &event);
        QApplication::processEvents();
        return event.isAccepted();
    }

    ProjectItem* addEffectTo(ProjectItem* bus)
    {
        auto* effect = manager.createItem(nullptr, QStringLiteral("Echo"), T::Effect);
        EffectEntry entry;
        entry.guid = QUuid::createUuid();
        entry.effectGuid = effect->guid();
        EXPECT_TRUE(bus->comp<VMixNode>()->effects.replace({entry}));
        manager.currentProject()->registry().touch(bus->guid());
        return effect;
    }

    // Only a child can inherit.
    template <typename Payload>
    static bool defines(const ProjectItem* item, const AuthoredGroup<Payload>& group)
    {
        return group.shared.localHistory && (!item->parent() || group.shared.mode == FieldGroupMode::Local);
    }

    ProjectItem* ownOutput(const ProjectItem* item) const
    {
        const auto& group = item->fieldGroups.output;
        return defines(item, group)
            ? manager.findItemByGuid(fromFieldGroupGuid(group.shared.localHistory->outputBusRef)) : nullptr;
    }

    QList<ProjectItem*> ownSends(const ProjectItem* item) const
    {
        QList<ProjectItem*> buses;
        const auto& group = item->fieldGroups.send;
        if (defines(item, group))
            for (const auto& send : group.shared.localHistory->sends)
                buses.push_back(manager.findItemByGuid(fromFieldGroupGuid(send.targetBusID)));
        return buses;
    }

    ProjectManager& manager = ProjectManager::instance();
    QTemporaryDir directory;
    const QVariant originalMode = QSettings().value(QStringLiteral("Blueprint/Mode"));
    std::unique_ptr<BlueprintPanel> panel;
    ProjectItem* effects = nullptr;
    ProjectItem* reverb = nullptr;
    ProjectItem* first = nullptr;
    ProjectItem* child = nullptr;
    ProjectItem* second = nullptr;
};

TEST_F(RouteCanvasTest, APulledLineConnectsTheWholeSelectionInOneStep)
{
    click(arrow(first));
    click(name(child));
    click(name(second), Qt::ControlModifier);
    drag(output(second), input(effects));
    EXPECT_EQ(ownOutput(child), effects);
    EXPECT_EQ(ownOutput(second), effects);

    drag(output(second), input(reverb), Qt::AltModifier);
    EXPECT_EQ(ownSends(child), QList{reverb});
    EXPECT_EQ(ownSends(second), QList{reverb});
    EXPECT_EQ(ownOutput(second), effects);

    ASSERT_TRUE(UndoRedoManager::instance().undo());
    EXPECT_TRUE(ownSends(child).isEmpty() && ownSends(second).isEmpty());
    ASSERT_TRUE(UndoRedoManager::instance().undo());
    EXPECT_EQ(ownOutput(child), nullptr);
    EXPECT_EQ(ownOutput(second), manager.getMasterBusItem());
}

TEST_F(RouteCanvasTest, DeletingTheLineOfAChildLetsItInherit)
{
    click(arrow(first));
    drag(output(child), input(effects));
    ASSERT_EQ(ownOutput(child), effects);

    for (const auto& strand : layout().strands)
        for (const auto& run : strand.runs)
            if (run.source == at(child)) click(position({*run.track, (run.port.y() + strand.lane) / 2}));
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Delete, {});
    QApplication::sendEvent(&canvas(), &press);
    EXPECT_EQ(ownOutput(child), nullptr);
    EXPECT_EQ(child->parent(), first) << "only the line is deleted";
}

TEST_F(RouteCanvasTest, ObjectsGoWhereTheyAreDropped)
{
    drag(output(first), input(effects));
    click(arrow(first));
    EXPECT_TRUE(drop(child, name(second)));
    EXPECT_EQ(child->parent(), second);
    EXPECT_TRUE(drop(child, name(first)));
    EXPECT_TRUE(drop(child, emptySpace()));
    EXPECT_EQ(child->parent(), nullptr);
    EXPECT_EQ(ownOutput(child), effects) << "it sounds as it did inside";
    EXPECT_TRUE(drop(child, input(reverb) + QPoint(60, 0)));
    EXPECT_EQ(ownOutput(child), reverb);

    EXPECT_TRUE(drop(child, name(first)));
    EXPECT_FALSE(drop(first, name(child)));
    EXPECT_FALSE(drop(effects, emptySpace()));
    EXPECT_EQ(first->parent(), nullptr);
    EXPECT_EQ(effects->parent(), manager.getMasterBusItem());
}

TEST_F(RouteCanvasTest, ABandSelectsEverythingItIsDrawnOver)
{
    click(arrow(first));
    const auto& rows = layout().rows;
    drag(position(rows.front().rect.topLeft()) - QPoint(8, 8), position(rows.back().rect.bottomRight()) + QPoint(-20, 8));
    EXPECT_EQ(canvas().selectedProjectItems(), (QList{first, child, second}));
}

TEST_F(RouteCanvasTest, FieldsAreLevelWithTheirObjectInAnyView)
{
    click(arrow(first));
    click(name(child));
    ASSERT_TRUE(fields());
    const auto offset = [&] {
        return fields()->sceneBoundingRect().center().y() * ThemeManager::instance().snapshot()->uiScale
            - layout().row(at(child))->rect.center().y();
    };
    panel->resize(1600, 200);
    for (const double zoom : {0.5, 1.0, 4.0}) {
        canvas().setZoomFactor(zoom);
        canvas().centerOnItem(*child);
        QApplication::processEvents();
        EXPECT_NEAR(offset(), 0, 1) << "at " << zoom;
    }
}

TEST_F(RouteCanvasTest, FieldsAreTheOnesTheObjectHas)
{
    auto& actions = ActionManager::instance();
    actions.clearAllForTesting();
    const auto unregister = qScopeGuard([&] { actions.clearAllForTesting(); });
    registerProjectActions(actions, &manager, nullptr);
    click(arrow(first));
    click(name(child));
    ASSERT_TRUE(fields());
    const auto shown = [&](NodeContentField field) {
        const QRectF area = fields()->sceneBoundingRect();
        for (qreal y = area.top(); y < area.bottom(); ++y)
            if (fields()->fieldAt({area.center().x(), y}) == field) return true;
        return false;
    };
    const auto play = [&](SelectionPlayType type) {
        EXPECT_TRUE(actions.execute(QStringLiteral("set_item_property"),
            {{"id", child->guid().toString(QUuid::WithoutBraces)}, {"property", "playType"},
             {"value", static_cast<int>(type)}}).success);
        QApplication::processEvents();
    };
    EXPECT_TRUE(shown(NodeContentField::Volume));
    EXPECT_FALSE(shown(NodeContentField::Loop)) << "only a Queue repeats its list";
    play(SelectionPlayType::Queue);
    EXPECT_TRUE(shown(NodeContentField::Loop));
    play(SelectionPlayType::Single);
    EXPECT_FALSE(shown(NodeContentField::Loop));
    EXPECT_TRUE(shown(NodeContentField::Volume));
}

TEST_F(RouteCanvasTest, NumbersTellHowManyOfWhatIsSelectedAreThere)
{
    auto* master = manager.getMasterBusItem();
    auto* effect = addEffectTo(reverb);
    manager.createItem(child, QStringLiteral("Sound"), T::Sound);
    QApplication::processEvents();
    const auto number = [&](const ProjectItem* item) { return routeParts(canvas().view(), at(item)).countText; };
    const auto onBuses = [&] { return QStringList{number(master), number(effects), number(reverb)}; };
    const QStringList none{{}, {}, {}};
    EXPECT_EQ(number(first), QStringLiteral("2"));

    click(arrow(first));
    click(name(child));
    EXPECT_EQ(number(first), QStringLiteral("1 / 2")) << "whatever is inside the selected one";
    EXPECT_EQ(number(child), QStringLiteral("1"));
    EXPECT_EQ(onBuses(), none) << "they are only on its way";
    click(name(master));
    EXPECT_EQ(number(first), QStringLiteral("2 / 2"));
    EXPECT_EQ(onBuses(), none);

    canvas().setSelectedProjectItems({effect});
    EXPECT_EQ(number(first), QStringLiteral("2"));
    EXPECT_EQ(onBuses(), (QStringList{{}, {}, QStringLiteral("1")}));
    click(input(master));
    EXPECT_EQ(number(master), QStringLiteral("1")) << "the Bus that uses it is folded away";
}

TEST_F(RouteCanvasTest, AFoldedBusIsLitForWhatIsInsideIt)
{
    auto* sender = manager.createItem(effects, QStringLiteral("Sender"), T::Bus);
    QApplication::processEvents();
    drag(position(layout().bus(at(sender))->output), input(reverb), Qt::AltModifier);
    click(name(reverb));
    const auto lit = [&](const ProjectItem* item) { return bool(canvas().view().relation->entries[at(item)]); };
    EXPECT_TRUE(lit(sender));
    EXPECT_FALSE(lit(effects)) << "what goes to the other Bus does not pass it";
    click(input(effects));
    ASSERT_FALSE(shows(sender));
    EXPECT_TRUE(lit(effects)) << "now it stands for the one inside";
}

TEST_F(RouteCanvasTest, NamesHaveTheirRoomWhateverIsNextToThem)
{
    auto* effect = addEffectTo(reverb);
    auto* longest = manager.createItem(child, QStringLiteral("A name that is a good deal longer than any other"), T::Container);
    auto* sound = manager.createItem(longest, QStringLiteral("Sound"), T::Sound);
    QApplication::processEvents();
    click(arrow(first), Qt::ControlModifier);
    ASSERT_TRUE(shows(sound));

    const QRectF bounds = layout().bounds;
    const auto check = [&](const char* state) {
        SCOPED_TRACE(state);
        QApplication::processEvents();
        EXPECT_EQ(layout().bounds, bounds) << "nothing moves";
        const auto& view = canvas().view();
        for (size_t entry = 0; entry < view.model.entries.size(); ++entry)
            EXPECT_LE(QFontMetricsF(routeTitleFont(view, entry)).horizontalAdvance(routeTitle(view, entry)),
                      routeParts(view, entry).name.width()) << routeTitle(view, entry).toStdString();
    };
    check("unsaved");
    canvas().setAuditionTarget(longest->guid(), true);
    click(name(sound));
    check("with an ear and a number");
    canvas().setSelectedProjectItems({effect});
    check("used by a Bus");
    ASSERT_TRUE(manager.saveProject());
    check("saved");
}

TEST_F(RouteCanvasTest, WhatIsUnfoldedStaysSoWhenTheProjectIsReopened)
{
    click(arrow(first));
    click(input(manager.getMasterBusItem()));
    ASSERT_TRUE(shows(child));
    ASSERT_FALSE(shows(effects));

    const QUuid childId = child->guid();
    const QUuid busId = effects->guid();
    const QString path = manager.currentProject()->projectPath;
    ASSERT_TRUE(manager.saveProject());
    manager.closeProject();
    auto prepared = ProjectManager::prepareProject(path);
    ASSERT_TRUE(prepared.project) << prepared.error.toStdString();
    ASSERT_TRUE(manager.commitPreparedProject(std::move(prepared)));
    manager.publishProjectOpened();
    QApplication::processEvents();
    EXPECT_TRUE(shows(manager.findItemByGuid(childId)));
    EXPECT_FALSE(shows(manager.findItemByGuid(busId)));
}

TEST_F(RouteCanvasTest, TheHiddenModeKnowsWhatHappensInTheOther)
{
    auto* added = manager.createItem(second, QStringLiteral("Added"), T::Container);
    EXPECT_TRUE(panel->canvas()->focusItem(added));
    click(name(second));
    panel->setMode(BlueprintPanel::Mode::SignalChain);
    EXPECT_EQ(panel->selectedProjectItems(), QList{second});

    panel->setSelectedProjectItems({first});
    panel->setMode(BlueprintPanel::Mode::Route);
    ASSERT_TRUE(fields());
    EXPECT_EQ(fields()->object(), first->guid());
}

}
