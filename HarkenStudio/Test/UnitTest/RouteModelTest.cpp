#include "ObjectRegistry.h"
#include "ProjectManager.h"
#include "UndoCommands.h"
#include "Core/BusRouteGraph.h"
#include "Core/Components/VAction.h"
#include "Core/Components/VSelection.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/MemorySettingsStorage.h"
#include "Core/PlatformContextService.h"
#include "Widgets/Blueprint/RouteLayout.h"
#include "Widgets/Blueprint/RouteRelation.h"

#include <gtest/gtest.h>

#include <QPainterPathStroker>
#include <QPen>
#include <QTemporaryDir>

#include <algorithm>
#include <map>
#include <random>
#include <set>
#include <string>

namespace {

using namespace harken::studio;
using T = ProjectItemType;

const RouteMetrics kMetrics{{304, 24}, 340, 8, 4, 32, 24, 12, 20, 12, 56, 16, 6, 8};

class RouteModelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        if (manager.isProjectOpen()) manager.closeProject();
        UndoRedoManager::instance().clear();
        PlatformContextService::instance().setStorageForTesting(std::make_unique<MemorySettingsStorage>());
        ASSERT_TRUE(directory.isValid());
        ProjectConfig config;
        config.name = QStringLiteral("RouteModelProject");
        config.location = directory.path();
        config.platforms = {{QUuid::createUuid(), QStringLiteral("Windows"), BasePlatform::Windows}};
        ASSERT_TRUE(manager.createProject(config));
        master = manager.getMasterBusItem();
    }

    void TearDown() override
    {
        if (manager.isProjectOpen()) manager.closeProject();
        UndoRedoManager::instance().clear();
    }

    ProjectItem* add(ProjectItem* parent, const QString& name, T type)
    {
        auto* item = manager.createItem(parent, name, type);
        EXPECT_NE(item, nullptr) << name.toStdString();
        return item;
    }

    static void setOutput(ProjectItem* item, const ProjectItem* bus)
    {
        item->fieldGroups.output.shared = {FieldGroupMode::Local, OutputFieldGroup{toFieldGroupGuid(bus->guid()), 0.0f}};
    }

    static void setSends(ProjectItem* item, const std::vector<const ProjectItem*>& buses)
    {
        if (item->type == T::Bus) {
            BusSendState state{item->guid(), {}, {}};
            for (const auto* bus : buses) state.sends.push_back({QUuid::createUuid(), bus->guid(), 0.0f, false, {}});
            EXPECT_TRUE(restoreBusSendState(*item, state));
            return;
        }
        SendFieldGroup group;
        for (const auto* bus : buses)
            group.sends.push_back({toFieldGroupGuid(QUuid::createUuid()), toFieldGroupGuid(bus->guid()), 0.0f, {}});
        item->fieldGroups.send.shared = {FieldGroupMode::Local, std::move(group)};
    }

    static void setSidechain(ProjectItem* item, const ProjectItem* bus)
    {
        item->fieldGroups.sidechain.shared = {FieldGroupMode::Local, SidechainFieldGroup{{{
            toFieldGroupGuid(QUuid::createUuid()), toFieldGroupGuid(bus->guid()), 0.0f, true, {}}}}};
    }

    void rebuild()
    {
        auto& registry = manager.currentProject()->registry();
        for (const auto& guid : registry.guids()) registry.touch(guid);
        model = buildRouteModel(*manager.currentProject());
        ASSERT_TRUE(model.graph.ok()) << model.graph.diagnostics.front().message.toStdString();
        listing = listRoutes(model, folds, false);
    }

    size_t at(const ProjectItem* item) const { return *model.find(item->guid()); }

    // What the cards list, by depth. A + stands for an arrow.
    std::string shown() const
    {
        QStringList rows;
        for (const auto& card : listing.cards)
            for (const auto& row : card)
                rows.append(QString(row.depth, QLatin1Char('-')) + model.entries[row.entry].name
                            + (row.foldable ? QStringLiteral("+") : QString()));
        return rows.join(QLatin1Char(' ')).toStdString();
    }

    void fold(const ProjectItem* item, RouteFold state)
    {
        folds.layers.insert(model.entries[at(item)].key(), state);
        listing = listRoutes(model, folds, false);
    }

    std::set<QString> names(const std::vector<bool>& entries) const
    {
        std::set<QString> result;
        for (size_t entry = 0; entry < entries.size(); ++entry)
            if (entries[entry]) result.insert(model.entries[entry].name);
        return result;
    }

    std::set<QString> routeNames(const std::vector<bool>& routes) const
    {
        std::set<QString> result;
        for (size_t route = 0; route < routes.size(); ++route)
            if (routes[route]) result.insert(model.entries[model.routes[route].source].name + QLatin1Char('>')
                                             + model.entries[model.routes[route].target].name);
        return result;
    }

    ProjectManager& manager = ProjectManager::instance();
    QTemporaryDir directory;
    ProjectItem* master = nullptr;
    RouteModel model;
    RouteFolds folds;
    RouteListing listing;
};

TEST_F(RouteModelTest, EveryKindOfRouteStartsAtTheObjectThatDefinesIt)
{
    auto* bus = add(master, QStringLiteral("Bus"), T::Bus);
    auto* reverb = add(master, QStringLiteral("Reverb"), T::Bus);
    auto* layer = add(nullptr, QStringLiteral("Layer"), T::Layer);
    auto* child = add(layer, QStringLiteral("Child"), T::Container);
    auto* sound = add(child, QStringLiteral("Sound"), T::Sound);
    setSends(layer, {reverb});
    setOutput(child, bus);
    setSends(sound, {});
    rebuild();

    EXPECT_EQ(routeNames(std::vector<bool>(model.routes.size(), true)),
              (std::set<QString>{QStringLiteral("Layer>Master Bus"), QStringLiteral("Layer>Reverb"), QStringLiteral("Child>Bus"),
                                 QStringLiteral("Bus>Master Bus"), QStringLiteral("Reverb>Master Bus")}))
        << model.entries[*model.master].name.toStdString();
    EXPECT_TRUE(model.defines(at(child), RouteKind::Output));
    EXPECT_FALSE(model.defines(at(child), RouteKind::Send));
    EXPECT_EQ(model.entries[at(child)].definers[static_cast<size_t>(RouteKind::Send)], at(layer));
    EXPECT_TRUE(model.ownsRouting(at(sound))) << "sending nowhere is a choice of its own";
    EXPECT_TRUE(model.entries[at(sound)].routes.empty());
}

TEST_F(RouteModelTest, ArrowsDecideWhatIsListedBelow)
{
    auto* bus = add(master, QStringLiteral("Bus"), T::Bus);
    auto* layer = add(nullptr, QStringLiteral("Layer"), T::Layer);
    auto* plain = add(layer, QStringLiteral("Plain"), T::Container);
    auto* group = add(layer, QStringLiteral("Group"), T::Layer);
    auto* sound = add(plain, QStringLiteral("Sound"), T::Sound);
    auto* deep = add(group, QStringLiteral("Deep"), T::Container);
    add(group, QStringLiteral("Other"), T::Container);
    auto* special = add(deep, QStringLiteral("Special"), T::Sound);
    setOutput(special, bus);
    rebuild();
    const auto next = [&](ProjectItem* item, RouteFold current, bool hideSounds = false) {
        return nextRouteFold(model, at(item), current, hideSounds);
    };
    const auto reveal = [&](ProjectItem* item) {
        revealRoute(model, folds, at(item), false);
        listing = listRoutes(model, folds, false);
    };

    EXPECT_EQ(shown(), "Layer+");
    fold(layer, RouteFold::Open);
    fold(group, RouteFold::Open);
    EXPECT_EQ(shown(), "Layer+ -Plain+ -Group+ --Deep+ --Other");
    EXPECT_EQ(listing.shownAs[at(special)], at(deep));
    fold(layer, RouteFold::Routed);
    EXPECT_EQ(shown(), "Layer+ -Group --Deep ---Special") << "all of it, so nothing inside has an arrow";
    fold(layer, RouteFold::Open);
    EXPECT_EQ(shown(), "Layer+ -Plain+ -Group+ --Deep+ --Other") << "the way it was left";

    EXPECT_EQ(next(layer, RouteFold::Closed), RouteFold::Routed);
    EXPECT_EQ(next(layer, RouteFold::Routed), RouteFold::Open);
    EXPECT_EQ(next(layer, RouteFold::Open), RouteFold::Closed);
    EXPECT_EQ(next(group, RouteFold::Closed), RouteFold::Open) << "only the outermost has a third state";
    EXPECT_EQ(next(layer, RouteFold::Closed, true), RouteFold::Open) << "nothing with its own routing is left";

    fold(layer, RouteFold::Routed);
    reveal(special);
    EXPECT_EQ(shown(), "Layer+ -Group --Deep ---Special") << "it is listed already";
    reveal(sound);
    EXPECT_EQ(shown(), "Layer+ -Plain+ --Sound -Group+ --Deep+ --Other");
    listing = listRoutes(model, folds, true);
    EXPECT_EQ(shown(), "Layer+ -Plain -Group+ --Deep --Other") << "no arrow without anything to list";
}

TEST_F(RouteModelTest, SelectionKeepsTheWholeWayThroughItLit)
{
    auto* voice = add(master, QStringLiteral("Voice"), T::Bus);
    auto* scene = add(voice, QStringLiteral("Scene"), T::Bus);
    auto* reverb = add(master, QStringLiteral("Reverb"), T::Bus);
    setSends(scene, {reverb});
    auto* layer = add(nullptr, QStringLiteral("Layer"), T::Layer);
    auto* child = add(layer, QStringLiteral("Child"), T::Container);
    add(child, QStringLiteral("Sound"), T::Sound);
    add(layer, QStringLiteral("Sibling"), T::Sound);
    setOutput(child, scene);
    setSends(layer, {reverb});
    rebuild();
    const auto relate = [&](std::vector<size_t> selected, std::vector<size_t> routes = {}, std::vector<size_t> users = {}) {
        return relateRoutes(model, {std::move(selected), std::move(routes), std::move(users)});
    };
    const auto route = [&](const ProjectItem* from, const ProjectItem* to) {
        return static_cast<size_t>(std::find_if(model.routes.begin(), model.routes.end(), [&](const auto& candidate) {
            return candidate.source == at(from) && candidate.target == at(to);
        }) - model.routes.begin());
    };

    auto lit = relate({at(child)});
    EXPECT_EQ(names(lit.entries), (std::set<QString>{QStringLiteral("Layer"), QStringLiteral("Child"), QStringLiteral("Sound"),
        QStringLiteral("Scene"), QStringLiteral("Voice"), QStringLiteral("Reverb"), QStringLiteral("Master Bus")}));
    EXPECT_FALSE(lit.routes[route(layer, master)]);
    EXPECT_TRUE(lit.routes[route(layer, reverb)]) << "the Send comes from the parent";
    EXPECT_EQ(lit.inside[at(layer)], 1u) << "what comes along with a selected object does not count";

    lit = relate({at(voice)});
    EXPECT_EQ(names(lit.entries), (std::set<QString>{QStringLiteral("Layer"), QStringLiteral("Child"), QStringLiteral("Sound"),
        QStringLiteral("Scene"), QStringLiteral("Voice"), QStringLiteral("Master Bus")}));
    EXPECT_EQ(routeNames(lit.routes), (std::set<QString>{QStringLiteral("Child>Scene"), QStringLiteral("Scene>Voice"), QStringLiteral("Voice>Master Bus")}));
    EXPECT_EQ(lit.inside[at(layer)], 2u) << "everything that sounds there counts";

    lit = relate({}, {route(layer, master)});
    EXPECT_EQ(names(lit.entries), (std::set<QString>{QStringLiteral("Layer"), QStringLiteral("Sibling"), QStringLiteral("Master Bus")}));

    lit = relate({}, {}, {at(child)});
    EXPECT_EQ(lit.inside[at(layer)], 1u);
    EXPECT_EQ(lit.inside[at(child)], 0u) << "a user of something does not stand for what is inside it";
    EXPECT_TRUE(lit.routes[route(child, scene)]);
}

TEST_F(RouteModelTest, UsersOfActionsAndVariablesAreFoundThroughTheirReferences)
{
    auto* layer = add(nullptr, QStringLiteral("Layer"), T::Layer);
    auto* sound = add(layer, QStringLiteral("Sound"), T::Sound);
    auto* container = add(layer, QStringLiteral("Container"), T::Container);
    auto* first = add(nullptr, QStringLiteral("First"), T::Action);
    auto* second = add(nullptr, QStringLiteral("Second"), T::Action);
    auto* used = add(nullptr, QStringLiteral("Used"), T::Variable);
    auto* unused = add(nullptr, QStringLiteral("Unused"), T::Variable);
    const auto step = [](VActionStep::Type type, const ProjectItem* target) {
        VActionStep result;
        result.type = type;
        result.targetGuid = target->guid();
        return result;
    };
    first->comp<VAction>()->steps = {step(VActionStep::Type::Play, layer), step(VActionStep::Type::PostAction, second)};
    second->comp<VAction>()->steps = {step(VActionStep::Type::Stop, sound), step(VActionStep::Type::PostAction, first)};
    container->comp<VSelection>()->selections.matchAxes = {used->guid()};
    rebuild();

    const auto users = routeUsers(*manager.currentProject(), {first});
    EXPECT_EQ(std::set<QUuid>(users.begin(), users.end()), (std::set<QUuid>{layer->guid(), sound->guid()}));
    EXPECT_EQ(routeUsers(*manager.currentProject(), {used}), std::vector{container->guid()});
    EXPECT_TRUE(routeUsers(*manager.currentProject(), {unused}).empty());
}

// The straight stretches of a line, and the room its last bend takes.
std::vector<QRectF> stretches(const RouteStrand& strand, const RouteRun& run)
{
    const auto between = [](const QPointF& a, const QPointF& b) { return QRectF(a, b).normalized(); };
    const QPointF bend(strand.bend, strand.lane);
    if (!run.track) return {between(run.port, bend), between(bend, strand.dock)};
    const QPointF first(*run.track, run.port.y());
    const QPointF second(*run.track, strand.lane);
    return {between(run.port, first), between(first, second), between(second, bend), between(bend, strand.dock)};
}

// How much there is to draw when everything the lines share is drawn once.
qreal drawnOnce(const RouteStrand& strand)
{
    qreal length = std::abs(strand.dock.y() - strand.lane);
    qreal start = strand.dock.x();
    std::map<qreal, std::pair<qreal, qreal>> tracks;
    for (const auto& run : strand.runs) {
        start = std::min(start, run.track.value_or(run.port.x()));
        if (!run.track) continue;
        length += *run.track - run.port.x();
        auto& [low, high] = tracks.try_emplace(*run.track, strand.lane, strand.lane).first->second;
        low = std::min(low, run.port.y());
        high = std::max(high, run.port.y());
    }
    for (const auto& [track, span] : tracks) length += span.second - span.first;
    return length + strand.dock.x() - start;
}

TEST_F(RouteModelTest, LinesStayApartAndOffTheCardsInAnyProject)
{
    std::mt19937 random(7);
    const auto pick = [&](const auto& list) { return list[random() % list.size()]; };
    std::vector<ProjectItem*> buses{master};
    for (int index = 0; index < 14; ++index)
        buses.push_back(add(pick(buses), QStringLiteral("Bus%1").arg(index), T::Bus));
    const auto below = [](const ProjectItem* item, const ProjectItem* above) {
        for (; item; item = item->parent()) if (item == above) return true;
        return false;
    };
    for (size_t index = 1; index < buses.size(); index += 3) {
        auto* target = buses[1 + random() % index];
        if (!below(target, buses[index]) && target != buses[index]->parent()) setSends(buses[index], {target});
    }
    // Nothing may send to the Bus it goes out to, so the two are drawn from different ones.
    std::vector<ProjectItem*> outputs;
    std::vector<ProjectItem*> returns;
    for (size_t index = 0; index < buses.size(); ++index) (index % 3 == 1 ? returns : outputs).push_back(buses[index]);
    std::vector<ProjectItem*> objects;
    for (int root = 0; root < 9; ++root) {
        auto* layer = add(nullptr, QStringLiteral("Layer%1").arg(root), T::Layer);
        objects.push_back(layer);
        for (int child = 0; child < 5; ++child) {
            objects.push_back(add(layer, QStringLiteral("Group%1_%2").arg(root).arg(child), T::Container));
            objects.push_back(add(objects.back(), QStringLiteral("Sound%1_%2").arg(root).arg(child), T::Sound));
        }
    }
    for (auto* object : objects) {
        if (object->parent() && random() % 3) continue;
        setOutput(object, pick(outputs));
        if (random() % 2) setSends(object, {pick(returns)});
        if (random() % 4 == 0) setSidechain(object, pick(returns));
    }
    rebuild();

    for (int round = 0; round < 24; ++round) {
        SCOPED_TRACE(round);
        for (const auto& entry : model.entries) {
            if (entry.isBus()) {
                if (random() % 5 == 0) folds.closedBuses.insert(entry.key());
                else folds.closedBuses.remove(entry.key());
            } else {
                folds.layers.insert(entry.key(), static_cast<RouteFold>(random() % 3));
            }
        }
        listing = listRoutes(model, folds, round % 4 == 3);
        const auto layout = layoutRoutes(model, listing, kMetrics, [&](size_t bus) {
            return QSizeF(110 + bus % 5 * 12, (bus + round) % 4 ? 32 : 110);
        });

        std::vector<std::pair<size_t, QRectF>> cards;
        for (const auto& card : layout.cards) cards.emplace_back(layout.rows[card.firstRow].entry, card.rect);
        for (const auto& bus : layout.buses) cards.emplace_back(bus.entry, bus.rect);
        for (size_t a = 0; a < cards.size(); ++a)
            for (size_t b = a + 1; b < cards.size(); ++b)
                EXPECT_FALSE(cards[a].second.intersects(cards[b].second));

        for (size_t a = 0; a < layout.strands.size(); ++a) {
            const auto& strand = layout.strands[a];
            EXPECT_EQ(strand.dock, layout.bus(strand.target)->input);
            for (const auto& run : strand.runs) {
                EXPECT_LT(run.port.x(), strand.dock.x()) << "sound travels to the right";
                for (const auto& stretch : stretches(strand, run)) {
                    for (const auto& [entry, rect] : cards)
                        EXPECT_FALSE(stretch.adjusted(0, -1, 0, 1).intersects(rect.adjusted(1, 0, -1, 0)))
                            << model.entries[run.source].name.toStdString() << " under " << model.entries[entry].name.toStdString();
                }
                for (size_t b = a + 1; b < layout.strands.size(); ++b) {
                    for (const auto& other : layout.strands[b].runs) {
                        if (other.port == run.port) continue;
                        const auto lines = stretches(strand, run);
                        const auto others = stretches(layout.strands[b], other);
                        for (size_t i = 0; i + 1 < lines.size(); ++i) {
                            for (size_t j = 0; j + 1 < others.size(); ++j) {
                                const QRectF shared = lines[i].adjusted(-2, -2, 2, 2) & others[j].adjusted(-2, -2, 2, 2);
                                EXPECT_LE(std::max(shared.width(), shared.height()), 4) << "lines may cross, not run along each other";
                            }
                        }
                    }
                }
            }

            std::vector<int> strength;
            for (size_t run = 0; run < strand.runs.size(); ++run) strength.push_back(static_cast<int>(random() % 3));
            const auto drawn = strand.lines(strength);
            qreal total = 0;
            for (const auto& line : drawn) total += line.length();
            EXPECT_LE(total, drawnOnce(strand) + kMetrics.cornerRadius * strand.runs.size()) << "only the rounded joints come on top";
            for (int level = 0; level < 3; ++level) {
                QPainterPath strong;
                for (size_t run = 0; run < drawn.size(); ++run) if (strength[run] >= level) strong.addPath(drawn[run]);
                const auto area = QPainterPathStroker(QPen(Qt::black, 8, Qt::SolidLine, Qt::SquareCap)).createStroke(strong);
                for (size_t run = 0; run < drawn.size(); ++run) {
                    if (strength[run] < level) continue;
                    auto alone = strand;
                    alone.runs = {strand.runs[run]};
                    const auto line = alone.lines({0}).front();
                    for (int step = 0; step <= 100; ++step)
                        EXPECT_TRUE(area.contains(line.pointAtPercent(step / 100.0))) << "a line stays complete at its own strength";
                }
            }
        }
    }
}

}
