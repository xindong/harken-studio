
#include "PropertyEditSession.h"
#include "ProjectManager.h"
#include "ActionManager.h"
#include "IPC/LegacySessionHandles.h"
#include "Components/VBus.h"
#include "Components/VEffect.h"
#include "Components/VMixNode.h"
#include "Components/VVariable.h"
#include "FilterAuthoring.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>
#include <vector>

namespace harken::studio {

namespace {

std::vector<PropertyEditSession*>& sessionRegistry()
{
    static std::vector<PropertyEditSession*> registry;
    return registry;
}

PlayablePropertyStateV1 overlaySlotState(
    ProjectItem& owner,
    const PlayablePropertyLocatorV1& locator,
    uint8_t propertyId,
    ProjectPlatformId platform)
{
    return PlayablePropertyAuthoringV1::readPlatformOverlay(
               owner, locator, propertyId, platform)
        .value_or(PlayablePropertyStateV1{false, {}});
}

} // namespace

PropertyEditSession::PropertyEditSession(ProjectItem* item, QString propertyName, QVariant startValue,
                                         const QObject* originator, PlatformScope platform)
    : item_(item)
    , propertyName_(std::move(propertyName))
    , startValue_(std::move(startValue))
    , originator_(originator)
    , platform_(platform)
{
    currentValue_ = startValue_;
    if (item_ && propertyName_ == QLatin1String("effects")) captureEffectStart();
    if (item_ && FilterAuthoring::isField(propertyName_)) captureFilterStart();
    if (isRouteEdit()) {
        platform_.reset();
        startValue_ = item_->comp<VMixNode>()->getField(propertyName_);
        currentValue_ = startValue_;
    } else if (item_) {
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName_);
        const auto locator = PlayablePropertyAuthoringV1::definitionLocator(*item_);
        if (field && locator) {
            playableLocator_ = *locator;
            playablePropertyId_ = field->id;
            capturePlayableStart();
            if (playableStartState_)
                propertyName_ = QString::fromLatin1(field->fieldName);
            else {
                playableLocator_.reset();
                playablePropertyId_ = 0;
            }
        }
    }
    sessionRegistry().push_back(this);
}

PropertyEditSession::PropertyEditSession(ProjectItem* owner,
                                         PlayablePropertyLocatorV1 locator,
                                         uint8_t propertyId,
                                         const QObject* originator,
                                         PlatformScope platform)
    : item_(owner)
    , originator_(originator)
    , playableLocator_(std::move(locator))
    , platform_(platform)
    , playablePropertyId_(propertyId)
{
    if (playableLocator_->kind != PlayablePropertyTargetKindV1::Definition) {
        state_ = State::Cancelled;
        return;
    }
    const auto* field = PlayablePropertyAuthoringV1::fieldById(propertyId);
    if (field) propertyName_ = QString::fromLatin1(field->fieldName);
    if (item_ && field) capturePlayableStart();
    sessionRegistry().push_back(this);
}

PropertyEditSession::~PropertyEditSession()
{
    if (state_ == State::Active)
        cancel();
    auto& registry = sessionRegistry();
    registry.erase(std::remove(registry.begin(), registry.end(), this), registry.end());
}

void PropertyEditSession::finishAllActive(bool commitChanges)
{
    emit ProjectManager::instance().activePropertyEditsFinishing(commitChanges);
    const std::vector<PropertyEditSession*> snapshot = sessionRegistry();
    for (PropertyEditSession* session : snapshot) {
        auto& registry = sessionRegistry();
        if (std::find(registry.begin(), registry.end(), session) == registry.end())
            continue;
        if (!session->isActive())
            continue;
        if (commitChanges) session->commit();
        else               session->cancel();
    }
}

void PropertyEditSession::cancelActiveFor(
    ProjectItem* owner, const PlayablePropertyLocatorV1& locator,
    uint8_t propertyId)
{
    const std::vector<PropertyEditSession*> snapshot = sessionRegistry();
    for (PropertyEditSession* session : snapshot) {
        if (!session || !session->isActive() || session->item_ != owner
            || session->playablePropertyId_ != propertyId
            || !session->playableLocator_
            || *session->playableLocator_ != locator)
            continue;
        session->cancel();
    }
}

void PropertyEditSession::cancelActiveFor(ProjectItem* owner, const QString& field)
{
    emit ProjectManager::instance().propertyEditsCancelling(owner, field);
    const auto sessions = sessionRegistry();
    for (auto* session : sessions) {
        if (!session->isActive() || session->item_ != owner) continue;
        const bool effects = (session->effectStartState_ && field == QLatin1String("effects"))
            || (owner && owner->type == ProjectItem::Type::Effect);
        const bool filter = session->filterStartState_ && (session->propertyName_ == field
            || field == QLatin1String("filter") || session->propertyName_ == QLatin1String("filter"));
        const bool routes = session->isRouteEdit() && session->propertyName_ == field;
        if (effects || filter || routes) session->cancel();
    }
}

void PropertyEditSession::captureFilterStart()
{
    const auto base = FilterAuthoring::readProperty(*item_, propertyName_);
    if (!base) return;
    PlayableStartSnapshot snapshot;
    snapshot.base = *base;
    snapshot.writesSharedBase = !platform_;
    if (platform_) {
        const auto state = FilterAuthoring::readProperty(*item_, QStringLiteral("filter"), *platform_, true);
        if (state) snapshot.overlays.append({*platform_, *state});
    }
    filterStartState_ = std::move(snapshot);
}

void PropertyEditSession::restoreFilterStart()
{
    for (const auto& [platform, state] : filterStartState_->overlays)
        FilterAuthoring::restoreProperty(*item_, QStringLiteral("filter"), state, platform);
    if (filterStartState_->writesSharedBase)
        FilterAuthoring::restoreProperty(*item_, propertyName_, filterStartState_->base, std::nullopt);
}

bool PropertyEditSession::previewFilter(const QJsonValue& value)
{
    return FilterAuthoring::setOverride(*item_, propertyName_, value, platform_);
}

bool PropertyEditSession::filterStateChanged() const
{
    if (filterStartState_->writesSharedBase
        && FilterAuthoring::readProperty(*item_, propertyName_) != filterStartState_->base) return true;
    for (const auto& [platform, state] : filterStartState_->overlays)
        if (FilterAuthoring::readProperty(*item_, QStringLiteral("filter"), platform, true) != state) return true;
    return false;
}

void PropertyEditSession::captureEffectStart()
{
    const auto* mix = item_->comp<VMixNode>();
    if (!mix) return;
    PlayableStartSnapshot snapshot;
    snapshot.writesSharedBase = !platform_;
    snapshot.base = {true, mix->effects.toJson()};
    if (platform_) {
        const auto found = mix->effectPlatforms.find(*platform_);
        snapshot.overlays.append({*platform_, found == mix->effectPlatforms.end()
            ? PlayablePropertyStateV1{false, {}}
            : PlayablePropertyStateV1{true, found->second.toJson()}});
    }
    effectStartState_ = std::move(snapshot);
}

void PropertyEditSession::restoreEffectStart()
{
    auto* mix = item_->comp<VMixNode>();
    if (effectStartState_->writesSharedBase)
        mix->effects = EffectChainLedger::fromJson(effectStartState_->base.value.toArray());
    for (const auto& [platform, value] : effectStartState_->overlays) {
        if (value.present) mix->effectPlatforms[platform] = EffectChainLedger::fromJson(value.value.toArray());
        else mix->effectPlatforms.erase(platform);
    }
}

bool PropertyEditSession::previewEffects(const QVariant& value)
{
    const auto json = QJsonValue::fromVariant(value);
    if (!json.isArray()) return false;
    const auto chain = EffectChainLedger::fromJson(json.toArray());
    auto* mix = item_->comp<VMixNode>();
    if (platform_) mix->effectPlatforms[*platform_] = chain;
    else mix->effects = chain;
    return true;
}

bool PropertyEditSession::isBusEdit() const
{
    return item_ && item_->comp<VBus>() && propertyName_ == QStringLiteral("pan");
}

bool PropertyEditSession::isRouteEdit() const
{
    return item_ && item_->type == ProjectItem::Type::Bus
        && (propertyName_ == QLatin1String("sends") || propertyName_ == QLatin1String("sidechains"));
}

bool PropertyEditSession::applyValue(const QVariant& value, bool live)
{
    if (item_->type == ProjectItem::Type::Effect) {
        auto* effect = item_->comp<VEffect>();
        return effect && effect->setField(propertyName_, value);
    }
    if (item_->type == ProjectItem::Type::Variable
        && propertyName_ == QLatin1String("defaultValue")) {
        auto* variable = item_->comp<VVariable>();
        return variable && variable->setField(propertyName_, value);
    }
    auto& pm = ProjectManager::instance();
    if (live)
        return isBusEdit() ? pm.applyBusPropertyLive(item_, propertyName_, value)
                           : pm.applyItemPropertyLive(item_, propertyName_, value);
    return isBusEdit() ? pm.writeBusPropertySilent(item_, propertyName_, value)
                       : pm.writeAudioPropertySilent(item_, propertyName_, value);
}

void PropertyEditSession::capturePlayableStart()
{
    if (!item_ || !playableLocator_)
        return;
    const bool sharedComponent = PlayablePropertyAuthoringV1::isComponentStored(playablePropertyId_);
    if (sharedComponent) platform_.reset();
    const auto base = PlayablePropertyAuthoringV1::readProperty(
        *item_, *playableLocator_, playablePropertyId_, std::nullopt);
    if (!base)
        return;
    PlayableStartSnapshot snap;
    snap.base = *base;
    snap.writesSharedBase = !platform_;
    if (platform_)
        snap.overlays.append(
            {*platform_, overlaySlotState(
                *item_, *playableLocator_, playablePropertyId_, *platform_)});
    playableStartState_ = std::move(snap);
    startValue_ = playableStartState_->base.value.toVariant();
    currentValue_ = startValue_;
}

void PropertyEditSession::restorePlayableStart()
{
    if (!item_ || !playableLocator_ || !playableStartState_)
        return;
    {
        for (auto it = playableStartState_->overlays.rbegin();
             it != playableStartState_->overlays.rend(); ++it) {
            PlayablePropertyAuthoringV1::restoreProperty(
                *item_, *playableLocator_, playablePropertyId_, it->second,
                it->first);
        }
        if (!playableStartState_->writesSharedBase)
            return;
    }
    PlayablePropertyAuthoringV1::restoreProperty(
        *item_, *playableLocator_, playablePropertyId_, playableStartState_->base,
        std::nullopt);
}

bool PropertyEditSession::previewPlayable(const QJsonValue& json)
{
    if (!item_ || !playableLocator_)
        return false;
    return PlayablePropertyAuthoringV1::setOverride(
        *item_, *playableLocator_, playablePropertyId_, json, platform_);
}

bool PropertyEditSession::playableStateChanged() const
{
    if (!item_ || !playableLocator_ || !playableStartState_)
        return false;
    const auto base = PlayablePropertyAuthoringV1::readProperty(
        *item_, *playableLocator_, playablePropertyId_, std::nullopt);
    if (!base || *base != playableStartState_->base)
        return true;
    for (const auto& overlay : playableStartState_->overlays) {
        if (overlaySlotState(
                *item_, *playableLocator_, playablePropertyId_, overlay.first)
            != overlay.second)
            return true;
    }
    return false;
}

void PropertyEditSession::preview(const QVariant& newValue)
{
    if (state_ != State::Active || !item_) return;
    if (isRouteEdit()) {
        if (item_->comp<VMixNode>()->setField(propertyName_, newValue)) {
            currentValue_ = newValue;
            ProjectManager::instance().applyBusRuntimeState(item_);
            ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        }
        return;
    }
    if (effectStartState_) {
        if (previewEffects(newValue)) {
            currentValue_ = newValue;
            ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        }
        return;
    }
    if (filterStartState_) {
        if (previewFilter(QJsonValue::fromVariant(newValue))) {
            currentValue_ = newValue;
            ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        }
        return;
    }
    if (playableLocator_ && playableStartState_) {
        const auto json = PlayablePropertyAuthoringV1::wireValueFromVariant(
            playablePropertyId_, newValue);
        if (json && previewPlayable(*json)) {
            currentValue_ = newValue;
            if (item_->type == ProjectItem::Type::Bus)
                ProjectManager::instance().pushBusPropertyLive(item_, propertyName_);
            ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        }
        return;
    }
    auto& pm = ProjectManager::instance();
    if (applyValue(newValue, true)) {
        currentValue_ = newValue;
        pm.notifyItemPropertyPreviewed(item_, propertyName_, originator_);
    }
}

void PropertyEditSession::commit()
{
    if (state_ != State::Active) return;
    state_ = State::Committed;
    if (!item_) return;
    if (isRouteEdit()) {
        item_->comp<VMixNode>()->setField(propertyName_, startValue_);
        if (currentValue_ == startValue_) return;
        ActionManager::instance().execute(QStringLiteral("set_item_property"),
            QJsonObject{
                {QStringLiteral("authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleForCurrentProject(item_))},
                {QStringLiteral("property"), propertyName_},
                {QStringLiteral("value"), QJsonValue::fromVariant(currentValue_)}},
            ActionSource::Internal, originator_);
        return;
    }
    if (effectStartState_) {
        restoreEffectStart();
        ActionManager::instance().execute(QStringLiteral("set_item_property"),
            playableActionArgs(QStringLiteral("set_override"), QJsonValue::fromVariant(currentValue_)),
            ActionSource::Internal, originator_);
        return;
    }

    if (filterStartState_) {
        if (!filterStateChanged()) return;
        restoreFilterStart();
        ActionManager::instance().execute(QStringLiteral("set_item_property"),
            playableActionArgs(QStringLiteral("set_override"), QJsonValue::fromVariant(currentValue_)),
            ActionSource::Internal, originator_);
        return;
    }

    if (playableLocator_ && playableStartState_) {
        if (!playableStateChanged()) return;
        const auto json = PlayablePropertyAuthoringV1::wireValueFromVariant(
            playablePropertyId_, currentValue_);
        if (!json) return;
        restorePlayableStart();
        ActionManager::instance().execute(
            QStringLiteral("set_item_property"),
            playableActionArgs(QStringLiteral("set_override"), *json),
            ActionSource::Internal, originator_);
        return;
    }
    if (currentValue_ == startValue_) return;

    applyValue(startValue_, false);
    if (isBusEdit()) {
        ActionManager::instance().execute(QStringLiteral("set_bus_properties"),
            QJsonObject{
                {QStringLiteral("bus_id"), static_cast<qint64>(LegacySessionHandles::handleForCurrentProject(item_))},
                {propertyName_, QJsonValue::fromVariant(currentValue_)}},
            ActionSource::Internal, originator_);
    } else {
        ActionManager::instance().execute(QStringLiteral("set_item_property"),
            QJsonObject{
                {QStringLiteral("authoring_handle"), static_cast<qint64>(LegacySessionHandles::handleForCurrentProject(item_))},
                {QStringLiteral("property"), propertyName_},
                {QStringLiteral("value"), QJsonValue::fromVariant(currentValue_)}},
            ActionSource::Internal, originator_);
    }
}

void PropertyEditSession::cancel()
{
    if (state_ != State::Active) return;
    state_ = State::Cancelled;
    if (!item_) return;
    if (isRouteEdit()) {
        item_->comp<VMixNode>()->setField(propertyName_, startValue_);
        currentValue_ = startValue_;
        ProjectManager::instance().applyBusRuntimeState(item_);
        ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        return;
    }
    if (effectStartState_) {
        restoreEffectStart();
        currentValue_ = startValue_;
        ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        return;
    }
    if (filterStartState_) {
        if (!filterStateChanged()) return;
        restoreFilterStart();
        currentValue_ = startValue_;
        ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        return;
    }
    if (playableLocator_ && playableStartState_) {
        restorePlayableStart();
        currentValue_ = startValue_;
        if (item_->type == ProjectItem::Type::Bus)
            ProjectManager::instance().pushBusPropertyLive(item_, propertyName_);
        ProjectManager::instance().notifyItemPropertyPreviewed(item_, propertyName_, originator_);
        return;
    }
    if (currentValue_ == startValue_) return;

    auto& pm = ProjectManager::instance();
    applyValue(startValue_, true);
    currentValue_ = startValue_;
    pm.notifyItemPropertyPreviewed(item_, propertyName_, originator_);
}

QJsonObject PropertyEditSession::playableActionArgs(
    const QString& operation, const QJsonValue& value) const
{
    QJsonObject args{
        {QStringLiteral("authoring_handle"),
         static_cast<qint64>(LegacySessionHandles::handleForCurrentProject(item_))},
        {QStringLiteral("property"), propertyName_},
        {QStringLiteral("override_operation"), operation},
        {QStringLiteral("value"), value}};
    if (platform_)
        args[QStringLiteral("platform_ids")] =
            QJsonArray{ProjectPlatformSemantics::idString(*platform_)};
    if (!playableLocator_ || playableLocator_->kind
            == PlayablePropertyTargetKindV1::Definition)
        return args;
    args[QStringLiteral("occurrence_kind")] = playableLocator_->kind
            == PlayablePropertyTargetKindV1::TrackClip
        ? QStringLiteral("track_clip") : QStringLiteral("container_child");
    args[QStringLiteral("occurrence_guid")] =
        playableLocator_->occurrenceGuid.toString(QUuid::WithoutBraces);
    args[QStringLiteral("occurrence_target_guid")] =
        playableLocator_->targetGuid.toString(QUuid::WithoutBraces);
    args[QStringLiteral("occurrence_ordinal")] = static_cast<qint64>(
        playableLocator_->stableOccurrenceOrdinal);
    return args;
}

}
