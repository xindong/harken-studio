
#pragma once

#include "../Component.h"
#include "../NumericFormat.h"
#include "../PropertyDescriptor.h"
#include "../ProjectTypes.h"
#include <harken_pack/PackProperties.h>
#include <QJsonObject>

#include <limits>

namespace harken::studio {

class VAudio : public ReflectedComponent<VAudio>
{
public:
    static constexpr ComponentType kType = ComponentType::Audio;
    ComponentType getType() const override { return kType; }

    static const PropertySchema& schema();

    VAudio() = default;
    ~VAudio() override = default;

    VAudio(VAudio&&) noexcept = default;
    VAudio& operator=(VAudio&&) noexcept = default;

    VAudio(const VAudio&) = default;
    VAudio& operator=(const VAudio&) = default;

    uint32_t loopCount = 1;
    uint8_t priority = 50;
    uint16_t overrideBits = 0;

    void toJsonExtra(QJsonObject& json) const override
    {
        json[QStringLiteral("overrideBits")] = overrideBits;
        json[QStringLiteral("outputBusOverride")] = false;
    }

    void fromJsonExtra(const QJsonObject& json) override
    {
        overrideBits = static_cast<uint16_t>(
            json[QStringLiteral("overrideBits")].toInt());
        if (!json.contains(QStringLiteral("outputBusOverride")))
            overrideBits &= ~0x1u;
    }
};

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#  pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
inline const PropertySchema& VAudio::schema()
{
    static const PropertySchema s = withOwner<VAudio>({
        { .field="loopCount", .type=PropType::Int, .label="Loop", .section=PropertySection::Playback,
          .min=HK_PACK_PROPERTY_LOOP_COUNT_MIN, .max=HK_PACK_PROPERTY_LOOP_COUNT_MAX, .def=1.0,
          .flags={ .segmented=true },
          .segments={
              { .value=1, .numeric=true, .numericMin=1,
                .numericMax=std::numeric_limits<int>::max() },
              { .text=kPositiveInfinityText, .value=0 },
          },
          .aliases={"loopcount"},
          .get=[](const harken::studio::IComponent* c) { return QVariant::fromValue(
              static_cast<qulonglong>(static_cast<const VAudio*>(c)->loopCount)); },
          .set=[](harken::studio::IComponent* c, const QVariant& value) {
              bool ok = false;
              const qulonglong raw = value.toULongLong(&ok);
              if (!ok || raw > std::numeric_limits<uint32_t>::max()) return false;
              static_cast<VAudio*>(c)->loopCount = static_cast<uint32_t>(raw);
              return true;
          } },

        { .field="priority", .jsonKey="Priority", .type=PropType::Int, .label="Priority",
          .section=PropertySection::PlaybackPriority, .min=0.0, .max=100.0, .def=50.0,
          .get=VNX_PROP_GETI(VAudio, priority), .set=VNX_PROP_SET_U8(VAudio, priority),
          .serializeWhen=[](const harken::studio::IComponent* c){ return static_cast<const VAudio*>(c)->priority != 50; } },

        { .field="overrideBits", .type=PropType::Int, .label="Override Bits", .section=PropertySection::Advanced,
          .flags={.serialize=false, .settableByName=false},
          .get=VNX_PROP_GETI(VAudio, overrideBits) },
    });
    return s;
}
#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

}
