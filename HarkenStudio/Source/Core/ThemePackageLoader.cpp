#include "ThemePackageLoader.h"

#include "ThemeColorResolver.h"
#include "ThemeMetricsDerivation.h"
#include "ComponentRecipeRegistry.h"
#include "ParameterPresenterRegistry.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <type_traits>
#include <utility>

namespace harken::studio {

namespace {

constexpr auto kBuiltinThemeId = "harken.studio.default";

const QStringList retiredColorTargets{
    QStringLiteral("nodeGraph.node.blueprintWaveform"),
    QStringLiteral("nodeGraph.node.waveformBg"), QStringLiteral("waveform.rawPeaks.background"),
    QStringLiteral("waveform.rawPeaks.centerLine"), QStringLiteral("nodeGraph.node.bodySelected"),
    QStringLiteral("nodeGraph.node.waveformCenter"), QStringLiteral("nodeGraph.node.borderNormal"),
    QStringLiteral("nodeGraph.node.borderHoverMix"), QStringLiteral("nodeGraph.node.sandboxBadgeBg"),
    QStringLiteral("nodeGraph.node.sandboxBadgeText"), QStringLiteral("nodeGraph.node.badgeOverride"),
    QStringLiteral("nodeGraph.node.badgeReceive"), QStringLiteral("nodeGraph.pin.control"),
    QStringLiteral("nodeGraph.pin.value"), QStringLiteral("nodeGraph.pin.ring"),
    QStringLiteral("nodeGraph.pin.targetOk"), QStringLiteral("nodeGraph.pin.targetBad"),
    QStringLiteral("blueprint.edgeLabelBg"), QStringLiteral("blueprint.placementChain"),
    QStringLiteral("blueprint.organizationChain"), QStringLiteral("blueprint.send"),
    QStringLiteral("track.backgroundAlternate"), QStringLiteral("timeline.trackBackgroundAlternate"),
    QStringLiteral("timeline.clipText"), QStringLiteral("timeline.clipSelected"),
    QStringLiteral("timeline.transition"), QStringLiteral("waveform.loopHandle"),
    QStringLiteral("waveform.multiBand.color0"), QStringLiteral("waveform.multiBand.color1"),
    QStringLiteral("waveform.multiBand.color2"),
    QStringLiteral("curve.parameterBinding"),
    QStringLiteral("meter.peakMeter.gradientYellow"), QStringLiteral("meter.peakMeter.rmsOverlay"),
    QStringLiteral("meter.spectrogram.gradientPeak"), QStringLiteral("meter.spectrogram.emptyHistory"),
    QStringLiteral("startup.wave.shadow"), QStringLiteral("startup.wave.low"), QStringLiteral("startup.wave.high"),
    QStringLiteral("startup.wave.highlight"), QStringLiteral("startup.logo.base"), QStringLiteral("startup.logo.mid"),
    QStringLiteral("startup.logo.highlight"),
    QStringLiteral("accent.hover"), QStringLiteral("background.hover"),
    QStringLiteral("meter.peakMeter.clipText"),
    QStringLiteral("meter.peakMeter.holdHalo"),
    QStringLiteral("shell.closeHover"), QStringLiteral("shell.closePressed"),
    QStringLiteral("component.switchTargetBackground"),
    QStringLiteral("text.disabled"), QStringLiteral("tool.all"),
    QStringLiteral("curve.ghost"), QStringLiteral("curve.lassoBorder"), QStringLiteral("curve.crosshairContrast"),
    QStringLiteral("meter.spectrum.fillBottom"), QStringLiteral("meter.spectrum.fillLowerMiddle"),
    QStringLiteral("meter.spectrum.fillTop"), QStringLiteral("meter.spectrum.fillUpperMiddle"),
    QStringLiteral("meter.spectrum.lineGlowMedium"), QStringLiteral("meter.spectrum.lineGlowNarrow"),
    QStringLiteral("meter.spectrum.lineGlowWide"), QStringLiteral("meter.spectrum.lineHighlight"),
    QStringLiteral("qtPalette.disabledButtonText"), QStringLiteral("qtPalette.disabledHighlight"),
    QStringLiteral("qtPalette.disabledText")};

const QList<std::pair<QString, QStringList>>& renamedStudioColorTokens()
{
    static const QList<std::pair<QString, QStringList>> keys{
        {QStringLiteral("accent.primary"), {QStringLiteral("global.state.activated")}},
        {QStringLiteral("accent.text"), {QStringLiteral("global.foreground.opposite")}},
        {QStringLiteral("background.hoverOverlay"), {QStringLiteral("global.overlay.hover")}},
        {QStringLiteral("background.selected"), {QStringLiteral("global.component.selected")}},
        {QStringLiteral("background.dropTarget"), {QStringLiteral("global.overlay.drop")}},
        {QStringLiteral("background.primary"), {QStringLiteral("global.background.container.content"),
            QStringLiteral("global.background.container.canvas")}},
        {QStringLiteral("background.secondary"), {QStringLiteral("global.component.input.background"),
            QStringLiteral("global.component.dropdown.background"), QStringLiteral("global.background.raised")}},
        {QStringLiteral("background.tertiary"), {QStringLiteral("global.component.button.background"),
            QStringLiteral("local.blueprint.node.body.background"), QStringLiteral("global.component.slider.unfill")}},
        {QStringLiteral("border.primary"), {QStringLiteral("global.background.border.panel"),
            QStringLiteral("global.background.border.zone")}},
        {QStringLiteral("border.secondary"), {QStringLiteral("global.component.button.border"),
            QStringLiteral("global.component.input.border"), QStringLiteral("global.component.dropdown.border"),
            QStringLiteral("global.component.table.border")}},
        {QStringLiteral("curve.lassoFill"), {QStringLiteral("global.overlay.lasso")}}};
    return keys;
}

QStringList renamedStudioColorTargets(const QString& key)
{
    QStringList targets;
    for (const auto& [oldKey, roleKeys] : renamedStudioColorTokens())
        if (oldKey == key)
            for (const auto& roleKey : roleKeys)
                for (const auto& role : studioDefaultColorRoles())
                    if (role.key == roleKey)
                        targets.append(role.bindings.first().target);
    return targets;
}

const QMap<QString, QString>& retiredAliasTargets()
{
    static const QMap<QString, QString> aliases{
        {QStringLiteral("component.background"), QStringLiteral("input.background")},
        {QStringLiteral("component.border"), QStringLiteral("input.border")},
        {QStringLiteral("status.info"), QStringLiteral("state.marked")},
        {QStringLiteral("status.stop"), QStringLiteral("state.stop")},
        {QStringLiteral("header.background"), QStringLiteral("table.shellBackground")},
        {QStringLiteral("header.tertiary"), QStringLiteral("table.shellBackground")},
        {QStringLiteral("tableHeader.background"), QStringLiteral("table.shellBackground")},
        {QStringLiteral("track.background"), QStringLiteral("timeline.trackBackground")},
        {QStringLiteral("blueprint.containment"), QStringLiteral("blueprint.connection")},
        {QStringLiteral("blueprint.nodePort"), QStringLiteral("blueprint.nodePortBackground")},
        {QStringLiteral("nodeGraph.pin.audio"), QStringLiteral("blueprint.nodePortBackground")},
        {QStringLiteral("nodeGraph.node.shadow"), QStringLiteral("blueprint.shadow")}};
    return aliases;
}

const QMap<QString, QString>& chartFrameSources()
{
    static const auto sources = [] {
        QMap<QString, QString> result;
        for (const auto& role : studioDefaultColorRoles())
        {
            if (role.key != QStringLiteral("global.component.table.background.shell")
                && role.key != QStringLiteral("global.background.container.canvas")
                && role.key != QStringLiteral("global.component.table.border"))
                continue;
            const QString& source = role.bindings.first().target;
            for (const auto& binding : role.bindings)
                if (binding.target != source)
                    result.insert(binding.target, source);
        }
        return result;
    }();
    return sources;
}

struct BuiltinThemeDefinition
{
    const char* id;
    const char* displayName;
};

constexpr BuiltinThemeDefinition kBuiltinThemes[]{
    {kBuiltinThemeId, "Harken"},
};

const BuiltinThemeDefinition* findBuiltinTheme(const QString& id)
{
    for (const auto& theme : kBuiltinThemes)
        if (id == QLatin1String(theme.id))
            return &theme;
    return nullptr;
}

ThemePackageDiagnostic diagnostic(ThemePackageErrorCode code,
                                  const QString& file,
                                  const QString& path,
                                  const QString& message)
{
    return ThemePackageDiagnostic{code, file, path, message};
}

class JsonGuard
{
public:
    JsonGuard(const QByteArray& json, int maximumDepth, int maximumNodes)
        : json_(json)
        , maximumDepth_(maximumDepth)
        , maximumNodes_(maximumNodes)
    {
    }

    std::optional<ThemePackageDiagnostic> inspect(const QString& file)
    {
        file_ = file;
        skipWhitespace();
        if (!parseValue(1, QStringLiteral("$")))
            return error_;
        skipWhitespace();
        if (position_ != json_.size())
            fail(ThemePackageErrorCode::InvalidJson, QStringLiteral("$"),
                 QStringLiteral("Unexpected trailing data."));
        return error_;
    }

private:
    bool parseValue(int depth, const QString& path)
    {
        if (depth > maximumDepth_)
            return fail(ThemePackageErrorCode::ResourceLimit, path,
                        QStringLiteral("JSON nesting depth exceeds the limit."));
        if (++nodes_ > maximumNodes_)
            return fail(ThemePackageErrorCode::ResourceLimit, path,
                        QStringLiteral("JSON node count exceeds the limit."));
        skipWhitespace();
        if (position_ >= json_.size())
            return failInvalid(path);
        const char value = json_.at(position_);
        if (value == '{')
            return parseObject(depth, path);
        if (value == '[')
            return parseArray(depth, path);
        if (value == '"')
        {
            QString ignored;
            return parseString(ignored, path);
        }
        const qsizetype start = position_;
        while (position_ < json_.size())
        {
            const char current = json_.at(position_);
            if (current == ',' || current == ']' || current == '}'
                || current == ' ' || current == '\t' || current == '\r'
                || current == '\n')
                break;
            ++position_;
        }
        return position_ > start || failInvalid(path);
    }

    bool parseObject(int depth, const QString& path)
    {
        ++position_;
        skipWhitespace();
        if (take('}'))
            return true;
        QSet<QString> keys;
        while (position_ < json_.size())
        {
            QString key;
            if (!parseString(key, path))
                return false;
            const QString keyPath = path + QLatin1Char('.') + key;
            if (keys.contains(key))
                return fail(ThemePackageErrorCode::DuplicateJsonKey, keyPath,
                            QStringLiteral("Duplicate JSON object key."));
            keys.insert(key);
            skipWhitespace();
            if (!take(':'))
                return failInvalid(keyPath);
            if (!parseValue(depth + 1, keyPath))
                return false;
            skipWhitespace();
            if (take('}'))
                return true;
            if (!take(','))
                return failInvalid(path);
            skipWhitespace();
        }
        return failInvalid(path);
    }

    bool parseArray(int depth, const QString& path)
    {
        ++position_;
        skipWhitespace();
        if (take(']'))
            return true;
        int index = 0;
        while (position_ < json_.size())
        {
            const QString itemPath = path + QLatin1Char('[')
                + QString::number(index++) + QLatin1Char(']');
            if (!parseValue(depth + 1, itemPath))
                return false;
            skipWhitespace();
            if (take(']'))
                return true;
            if (!take(','))
                return failInvalid(path);
            skipWhitespace();
        }
        return failInvalid(path);
    }

    bool parseString(QString& output, const QString& path)
    {
        if (position_ >= json_.size() || json_.at(position_) != '"')
            return failInvalid(path);
        const qsizetype start = position_++;
        bool escaped = false;
        while (position_ < json_.size())
        {
            const char current = json_.at(position_++);
            if (escaped)
            {
                escaped = false;
                continue;
            }
            if (current == '\\')
            {
                escaped = true;
                continue;
            }
            if (current == '"')
            {
                const QByteArray token = json_.mid(start, position_ - start);
                QJsonParseError parseError;
                const QJsonDocument decoded = QJsonDocument::fromJson(
                    QByteArray("[") + token + QByteArray("]"), &parseError);
                if (parseError.error != QJsonParseError::NoError
                    || !decoded.isArray() || decoded.array().size() != 1
                    || !decoded.array().at(0).isString())
                    return failInvalid(path);
                output = decoded.array().at(0).toString();
                return true;
            }
        }
        return failInvalid(path);
    }

    void skipWhitespace()
    {
        if (position_ == 0 && json_.startsWith("\xEF\xBB\xBF"))
            position_ = 3;
        while (position_ < json_.size())
        {
            const char value = json_.at(position_);
            if (value != ' ' && value != '\t' && value != '\r' && value != '\n')
                break;
            ++position_;
        }
    }

    bool take(char expected)
    {
        if (position_ >= json_.size() || json_.at(position_) != expected)
            return false;
        ++position_;
        return true;
    }

    bool failInvalid(const QString& path)
    {
        return fail(ThemePackageErrorCode::InvalidJson, path,
                    QStringLiteral("Malformed JSON."));
    }

    bool fail(ThemePackageErrorCode code,
              const QString& path,
              const QString& message)
    {
        if (!error_)
            error_ = diagnostic(code, file_, path, message);
        return false;
    }

    const QByteArray& json_;
    int maximumDepth_;
    int maximumNodes_;
    qsizetype position_ = 0;
    int nodes_ = 0;
    QString file_;
    std::optional<ThemePackageDiagnostic> error_;
};

bool isContained(const QString& parent, const QString& child)
{
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
    const QString normalizedParent = QDir::fromNativeSeparators(parent);
    const QString normalizedChild = QDir::fromNativeSeparators(child);
    if (QString::compare(normalizedParent, normalizedChild, sensitivity) == 0)
        return true;
    QString prefix = normalizedParent;
    if (!prefix.endsWith(QLatin1Char('/')))
        prefix += QLatin1Char('/');
    return normalizedChild.startsWith(prefix, sensitivity);
}

std::optional<QString> constrainedPath(const QString& packageRoot,
                                       const QString& relativePath,
                                       bool mustExist,
                                       const QString& file,
                                       const QString& fieldPath,
                                       QList<ThemePackageDiagnostic>& diagnostics)
{
    const QString normalized = QDir::cleanPath(
        QDir::fromNativeSeparators(relativePath));
    if (relativePath.isEmpty() || QDir::isAbsolutePath(relativePath)
        || normalized == QStringLiteral("..")
        || normalized.startsWith(QStringLiteral("../")))
    {
        diagnostics.append(diagnostic(
            ThemePackageErrorCode::PathEscape, file, fieldPath,
            QStringLiteral("Theme paths must remain relative to the package root.")));
        return std::nullopt;
    }

    const QString packageCanonical = QFileInfo(packageRoot).canonicalFilePath();
    const QString absolute = QDir(packageRoot).absoluteFilePath(normalized);
    QFileInfo target(absolute);
    if (mustExist && (!target.exists() || !target.isFile()))
    {
        diagnostics.append(diagnostic(
            ThemePackageErrorCode::FileNotFound, file, fieldPath,
            QStringLiteral("Referenced theme file does not exist.")));
        return std::nullopt;
    }

    QFileInfo ancestor = target;
    while (!ancestor.exists() && !ancestor.absoluteFilePath().isEmpty())
    {
        const QDir parent = ancestor.absoluteDir();
        if (parent.absolutePath() == ancestor.absoluteFilePath())
            break;
        ancestor = QFileInfo(parent.absolutePath());
    }
    const QString resolved = target.exists()
        ? target.canonicalFilePath()
        : ancestor.canonicalFilePath();
    if (packageCanonical.isEmpty() || resolved.isEmpty()
        || !isContained(packageCanonical, resolved))
    {
        diagnostics.append(diagnostic(
            ThemePackageErrorCode::PathEscape, file, fieldPath,
            QStringLiteral("Theme path resolves outside the package root.")));
        return std::nullopt;
    }
    return mustExist ? target.canonicalFilePath() : normalized;
}

std::optional<QByteArray> readJsonFile(
    const QString& absolutePath,
    const QString& displayPath,
    const ThemePackageLoadLimits& limits,
    qsizetype& totalBytes,
    QList<ThemePackageDiagnostic>& diagnostics)
{
    QFile file(absolutePath);
    const qint64 size = file.size();
    if (size < 0 || size > limits.maximumFileBytes
        || totalBytes > limits.maximumTotalBytes - size)
    {
        diagnostics.append(diagnostic(
            ThemePackageErrorCode::ResourceLimit, displayPath,
            QStringLiteral("$"),
            QStringLiteral("Theme JSON read budget exceeded.")));
        return std::nullopt;
    }
    if (!file.open(QIODevice::ReadOnly))
    {
        diagnostics.append(diagnostic(
            ThemePackageErrorCode::FileNotFound, displayPath,
            QStringLiteral("$"), QStringLiteral("Theme JSON file cannot be read.")));
        return std::nullopt;
    }
    const QByteArray bytes = file.readAll();
    totalBytes += bytes.size();
    if (const auto guard = JsonGuard(bytes, limits.maximumJsonDepth,
                                     limits.maximumJsonNodes)
                               .inspect(displayPath))
    {
        diagnostics.append(*guard);
        return std::nullopt;
    }
    return bytes;
}

struct SemanticDocuments
{
    ThemeTokenDto tokens;
    std::optional<ThemeColorDefinitionDto> colors;
    ThemeVisualDto curve;
    ThemeVisualDto meter;
    ThemeVisualDto waveform;
    ThemeVisualDto nodeGraph;
    ThemeVisualDto blueprint;
    ThemeVisualDto timeline;
    ThemeVisualDto music;
    ThemeVisualDto log;
    ThemeVisualDto ai;
    ThemePresenterMapDto presenters;
    ThemeRecipeMapDto recipes;
    ThemeAssetMapDto assets;
};

struct DiscoveredPackage
{
    QString root;
    QString displayRoot;
    ThemeManifestDto manifest;
    qsizetype manifestBytes = 0;
};

template<typename T>
void overlayMap(QMap<QString, T>& destination, const QMap<QString, T>& source)
{
    for (auto it = source.constBegin(); it != source.constEnd(); ++it)
        destination.insert(it.key(), it.value());
}

void overlay(SemanticDocuments& destination, const SemanticDocuments& source)
{
    overlayMap(destination.tokens.colors, source.tokens.colors);
    overlayMap(destination.tokens.metrics, source.tokens.metrics);
    for (auto it = source.tokens.fonts.constBegin();
         it != source.tokens.fonts.constEnd(); ++it)
    {
        ThemeFontRoleDto role = destination.tokens.fonts.value(it.key());
        if (it->family) {
            role.family = it->family;
            role.source = it->source;
            role.fallbackFamilies = it->fallbackFamilies;
        }
        if (it->pointSize)
            role.pointSize = it->pointSize;
        if (it->weight)
            role.weight = it->weight;
        destination.tokens.fonts.insert(it.key(), std::move(role));
    }
    overlayMap(destination.curve.colors, source.curve.colors);
    overlayMap(destination.curve.metrics, source.curve.metrics);
    overlayMap(destination.meter.colors, source.meter.colors);
    overlayMap(destination.meter.metrics, source.meter.metrics);
    overlayMap(destination.waveform.colors, source.waveform.colors);
    overlayMap(destination.waveform.metrics, source.waveform.metrics);
#define OVERLAY_VISUAL(name)                                                      \
    overlayMap(destination.name.colors, source.name.colors);                      \
    overlayMap(destination.name.metrics, source.name.metrics)
    OVERLAY_VISUAL(nodeGraph);
    OVERLAY_VISUAL(blueprint);
    OVERLAY_VISUAL(timeline);
    OVERLAY_VISUAL(music);
    OVERLAY_VISUAL(log);
    OVERLAY_VISUAL(ai);
#undef OVERLAY_VISUAL
    overlayMap(destination.presenters.contexts, source.presenters.contexts);
    for (const ThemeComponentRecipeDto& sourceRecipe : source.recipes.recipes)
    {
        auto destinationIt = std::find_if(
            destination.recipes.recipes.begin(),
            destination.recipes.recipes.end(),
            [&sourceRecipe](const ThemeComponentRecipeDto& candidate) {
                return candidate.host == sourceRecipe.host
                    && candidate.breakpoint == sourceRecipe.breakpoint;
            });
        if (destinationIt == destination.recipes.recipes.end())
            destination.recipes.recipes.append(sourceRecipe);
        else
            *destinationIt = sourceRecipe;
    }
    overlayMap(destination.assets.assets, source.assets.assets);
}

struct Version
{
    int major = 0;
    int minor = 0;
    int patch = 0;
};

std::optional<Version> parseVersion(QString text)
{
    const qsizetype suffix = text.indexOf(QLatin1Char('-'));
    if (suffix >= 0)
        text.truncate(suffix);
    const QStringList parts = text.split(QLatin1Char('.'));
    if (parts.isEmpty() || parts.size() > 3)
        return std::nullopt;
    Version version;
    int* fields[] = {&version.major, &version.minor, &version.patch};
    for (qsizetype index = 0; index < parts.size(); ++index)
    {
        bool ok = false;
        const int value = parts.at(index).toInt(&ok);
        if (!ok || value < 0)
            return std::nullopt;
        *fields[index] = value;
    }
    return version;
}

bool isStableId(const QString& value)
{
    static const QRegularExpression pattern(
        QStringLiteral("^[a-z0-9][a-z0-9._-]{0,127}$"));
    return pattern.match(value).hasMatch();
}

int compareVersion(const Version& left, const Version& right)
{
    if (left.major != right.major)
        return left.major < right.major ? -1 : 1;
    if (left.minor != right.minor)
        return left.minor < right.minor ? -1 : 1;
    if (left.patch != right.patch)
        return left.patch < right.patch ? -1 : 1;
    return 0;
}

bool versionMatches(const QString& range, const QString& current)
{
    if (range.trimmed() == QStringLiteral("*"))
        return true;
    const auto actual = parseVersion(current);
    if (!actual)
        return false;
    const QStringList clauses = range.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (clauses.isEmpty())
        return false;
    for (QString clause : clauses)
    {
        QString operation = QStringLiteral("=");
        if (clause.startsWith(QStringLiteral(">="))
            || clause.startsWith(QStringLiteral("<=")))
        {
            operation = clause.left(2);
            clause.remove(0, 2);
        }
        else if (clause.startsWith(QLatin1Char('>'))
                 || clause.startsWith(QLatin1Char('<'))
                 || clause.startsWith(QLatin1Char('=')))
        {
            operation = clause.left(1);
            clause.remove(0, 1);
        }
        const auto expected = parseVersion(clause);
        if (!expected)
            return false;
        const int comparison = compareVersion(*actual, *expected);
        if ((operation == QStringLiteral("=") && comparison != 0)
            || (operation == QStringLiteral(">=") && comparison < 0)
            || (operation == QStringLiteral("<=") && comparison > 0)
            || (operation == QStringLiteral(">") && comparison <= 0)
            || (operation == QStringLiteral("<") && comparison >= 0))
            return false;
    }
    return true;
}

bool compatible(const DiscoveredPackage& package,
                const ThemePackageLoadOptions& options,
                QList<ThemePackageDiagnostic>& diagnostics)
{
    if (package.manifest.compatibility.harkenVersionRange
        && !versionMatches(*package.manifest.compatibility.harkenVersionRange,
                           options.harkenVersion))
    {
        diagnostics.append(diagnostic(
            ThemePackageErrorCode::UnsupportedCompatibility,
            package.displayRoot + QStringLiteral("/manifest.json"),
            QStringLiteral("$.compatibility.harkenVersion"),
            QStringLiteral("Theme does not support this Harken version.")));
        return false;
    }
    for (qsizetype index = 0;
         index < package.manifest.compatibility.capabilities.size(); ++index)
    {
        const QString& capability =
            package.manifest.compatibility.capabilities.at(index);
        if (!options.supportedCapabilities.contains(capability))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnsupportedCompatibility,
                package.displayRoot + QStringLiteral("/manifest.json"),
                QStringLiteral("$.compatibility.capabilities[")
                    + QString::number(index) + QLatin1Char(']'),
                QStringLiteral("Theme requires an unsupported capability.")));
            return false;
        }
    }
    return true;
}

template<typename Dto>
bool appendParsed(const ThemePackageParseResult<Dto>& parsed,
                  Dto& output,
                  QList<ThemePackageDiagnostic>& diagnostics)
{
    if (!parsed.ok())
    {
        diagnostics.append(parsed.diagnostics);
        return false;
    }
    output = *parsed.value;
    return true;
}

std::optional<SemanticDocuments> loadDocuments(
    const DiscoveredPackage& package,
    const ThemePackageLoadOptions& options,
    qsizetype& totalBytes,
    bool usesStudioRoles,
    QList<ThemePackageDiagnostic>& diagnostics)
{
    SemanticDocuments documents;
    const auto load = [&](const QString& relative,
                          const QString& fieldPath) -> std::optional<QByteArray> {
        const QString manifestFile =
            package.displayRoot + QStringLiteral("/manifest.json");
        const auto path = constrainedPath(package.root, relative, true,
                                          manifestFile, fieldPath, diagnostics);
        if (!path)
            return std::nullopt;
        return readJsonFile(*path, package.displayRoot + QLatin1Char('/')
                                      + QDir::fromNativeSeparators(relative),
                            options.limits, totalBytes, diagnostics);
    };

    const auto tokens = load(package.manifest.entries.tokens,
                             QStringLiteral("$.entries.tokens"));
    const auto curve = load(package.manifest.entries.visuals.curve,
                            QStringLiteral("$.entries.visuals.curve"));
    const auto meter = load(package.manifest.entries.visuals.meter,
                            QStringLiteral("$.entries.visuals.meter"));
    const auto waveform = load(package.manifest.entries.visuals.waveform,
                               QStringLiteral("$.entries.visuals.waveform"));
    QMap<QString, QByteArray> domainVisuals;
    const auto loadDomainVisual = [&](const QString& name,
                                      const std::optional<QString>& relative) {
        if (!relative)
            return true;
        const auto bytes = load(*relative, QStringLiteral("$.entries.visuals.")
                                               + name);
        if (!bytes)
            return false;
        domainVisuals.insert(name, *bytes);
        return true;
    };
    const bool domainVisualsLoaded =
        loadDomainVisual(QStringLiteral("nodeGraph"),
                         package.manifest.entries.visuals.nodeGraph)
        && loadDomainVisual(QStringLiteral("blueprint"),
                            package.manifest.entries.visuals.blueprint)
        && loadDomainVisual(QStringLiteral("timeline"),
                            package.manifest.entries.visuals.timeline)
        && loadDomainVisual(QStringLiteral("music"),
                            package.manifest.entries.visuals.music)
        && loadDomainVisual(QStringLiteral("log"),
                            package.manifest.entries.visuals.log)
        && loadDomainVisual(QStringLiteral("ai"),
                            package.manifest.entries.visuals.ai);
    const auto assets = load(package.manifest.entries.assetMap,
                             QStringLiteral("$.entries.assetMap"));
    std::optional<QByteArray> presenters;
    if (package.manifest.entries.presenters)
    {
        presenters = load(*package.manifest.entries.presenters,
                          QStringLiteral("$.entries.presenters"));
    }
    std::optional<QByteArray> recipes;
    if (package.manifest.entries.recipes)
    {
        recipes = load(*package.manifest.entries.recipes,
                       QStringLiteral("$.entries.recipes"));
    }
    std::optional<QByteArray> colors;
    if (package.manifest.entries.colors)
        colors = load(*package.manifest.entries.colors, QStringLiteral("$.entries.colors"));
    if (!tokens || !curve || !meter || !waveform || !domainVisualsLoaded
        || !assets
        || (package.manifest.entries.presenters && !presenters)
        || (package.manifest.entries.recipes && !recipes)
        || (package.manifest.entries.colors && !colors))
        return std::nullopt;

    const QString prefix = package.displayRoot + QLatin1Char('/');
    if (!appendParsed(parseThemeTokens(*tokens, prefix
                                      + package.manifest.entries.tokens),
                      documents.tokens, diagnostics)
        || !appendParsed(parseThemeVisual(
                             *curve, prefix
                                 + package.manifest.entries.visuals.curve),
                         documents.curve, diagnostics)
        || !appendParsed(parseThemeVisual(
                             *meter, prefix
                                 + package.manifest.entries.visuals.meter),
                         documents.meter, diagnostics)
        || !appendParsed(parseThemeVisual(
                             *waveform, prefix
                                 + package.manifest.entries.visuals.waveform),
                         documents.waveform, diagnostics))
        return std::nullopt;

    const auto parseDomainVisual = [&](const QString& name,
                                       const std::optional<QString>& relative,
                                       ThemeVisualDto& output) {
        if (!relative)
            return true;
        return appendParsed(
            parseThemeVisual(domainVisuals.value(name), prefix + *relative),
            output, diagnostics);
    };
    if (!parseDomainVisual(QStringLiteral("nodeGraph"),
                           package.manifest.entries.visuals.nodeGraph,
                           documents.nodeGraph)
        || !parseDomainVisual(QStringLiteral("blueprint"),
                              package.manifest.entries.visuals.blueprint,
                              documents.blueprint)
        || !parseDomainVisual(QStringLiteral("timeline"),
                              package.manifest.entries.visuals.timeline,
                              documents.timeline)
        || !parseDomainVisual(QStringLiteral("music"),
                              package.manifest.entries.visuals.music,
                              documents.music)
        || !parseDomainVisual(QStringLiteral("log"),
                              package.manifest.entries.visuals.log,
                              documents.log)
        || !parseDomainVisual(QStringLiteral("ai"),
                              package.manifest.entries.visuals.ai,
                              documents.ai)
        || (presenters
            && !appendParsed(parseThemePresenters(
                                 *presenters, prefix
                                     + *package.manifest.entries.presenters),
                             documents.presenters, diagnostics))
        || (recipes
            && !appendParsed(parseThemeRecipes(
                                 *recipes, prefix
                                     + *package.manifest.entries.recipes),
                             documents.recipes, diagnostics))
        || !appendParsed(parseThemeAssetMap(
                             *assets, prefix
                                 + package.manifest.entries.assetMap),
                         documents.assets, diagnostics))
        return std::nullopt;

    const QString legacyRuler = QStringLiteral("ruler.background");
    const std::pair<QString, ThemeVisualDto SemanticDocuments::*> rulerTargets[]{
        {QStringLiteral("curve.rulerBackground"), &SemanticDocuments::curve},
        {QStringLiteral("waveform.rulerBackground"), &SemanticDocuments::waveform},
        {QStringLiteral("meter.rulerBackground"), &SemanticDocuments::meter},
        {QStringLiteral("timeline.rulerBackground"), &SemanticDocuments::timeline}};
    QSet<QString> explicitTargets;
    if (colors)
    {
        const auto parsed = parseThemeColorDefinition(
            *colors, prefix + *package.manifest.entries.colors, package.manifest.schemaVersion);
        if (!parsed.ok())
        {
            diagnostics.append(parsed.diagnostics);
            return std::nullopt;
        }
        documents.colors = *parsed.value;
        for (auto& role : documents.colors->roles)
        {
            role.bindings.removeIf([](const ThemeColorBinding& binding) { return retiredColorTargets.contains(binding.target); });
            QVector<ThemeColorBinding> expanded;
            for (const auto& binding : role.bindings)
            {
                const auto targets = renamedStudioColorTargets(binding.target);
                if (targets.isEmpty())
                    expanded.append(binding);
                for (const auto& target : targets)
                    expanded.append({target, binding.alpha});
            }
            QSet<QString> seen;
            QVector<ThemeColorBinding> kept;
            for (auto binding : expanded)
            {
                const auto alias = retiredAliasTargets().constFind(binding.target);
                if (alias != retiredAliasTargets().cend())
                    binding.target = alias.value();
                if (seen.contains(binding.target))
                    continue;
                seen.insert(binding.target);
                kept.append(std::move(binding));
            }
            role.bindings = std::move(kept);
        }
        for (const auto& role : std::as_const(documents.colors->roles))
            for (const auto& binding : role.bindings)
                explicitTargets.insert(binding.target);
        for (auto& role : documents.colors->roles)
        {
            const auto old = std::find_if(role.bindings.begin(), role.bindings.end(),
                [&](const ThemeColorBinding& binding) { return binding.target == legacyRuler; });
            if (old == role.bindings.end())
                continue;
            const auto alpha = old->alpha;
            role.bindings.erase(old);
            for (const auto& [key, visual] : rulerTargets)
                if (!explicitTargets.contains(key) && !(documents.*visual).colors.contains(key))
                    role.bindings.append({key, alpha});
        }
    }
    for (const auto& key : retiredColorTargets)
    {
        documents.tokens.colors.remove(key);
        documents.curve.colors.remove(key);
        documents.nodeGraph.colors.remove(key);
        documents.blueprint.colors.remove(key);
        documents.timeline.colors.remove(key);
        documents.waveform.colors.remove(key);
        documents.meter.colors.remove(key);
    }
    for (const auto& key : {QStringLiteral("waveform.multiBand.alpha"), QStringLiteral("waveform.multiBand.gain0"),
                            QStringLiteral("waveform.multiBand.gain1"), QStringLiteral("waveform.multiBand.gain2")})
        documents.waveform.metrics.remove(key);
    documents.meter.metrics.remove(QStringLiteral("meter.peakMeter.gradientYellowStop"));
    const QString rulerColor = documents.tokens.colors.take(legacyRuler);
    const bool defaultRoles = usesStudioRoles && !documents.colors;
    if (defaultRoles)
    {
        const auto moveVisualColor = [&](ThemeVisualDto& visual, const QString& target, const QString& oldRole) {
            const QString value = visual.colors.take(target);
            if (!value.isEmpty() && !documents.tokens.colors.contains(oldRole) && !documents.tokens.sources.contains(oldRole))
                documents.tokens.colors.insert(oldRole, value);
        };
        moveVisualColor(documents.waveform, QStringLiteral("waveform.fadeHandle"), QStringLiteral("local.waveform.fade"));
        moveVisualColor(documents.curve, QStringLiteral("curve.gridFade"), QStringLiteral("local.curve.grid.fade"));
        documents.waveform.colors.remove(QStringLiteral("waveform.grid"));
        documents.waveform.colors.remove(QStringLiteral("waveform.dbScale.grid"));
        documents.timeline.colors.remove(QStringLiteral("timeline.grid"));
        for (const auto& [target, source] : chartFrameSources().asKeyValueRange())
        {
            documents.tokens.colors.remove(target);
            documents.curve.colors.remove(target);
            documents.meter.colors.remove(target);
            documents.timeline.colors.remove(target);
            documents.waveform.colors.remove(target);
        }
    }
    else if (!rulerColor.isEmpty())
    {
        for (const auto& [key, visual] : rulerTargets)
        {
            auto& assignments = (documents.*visual).colors;
            if (!assignments.contains(key) && !explicitTargets.contains(key))
                assignments.insert(key, rulerColor);
        }
    }
    const auto migrateToken = [&](const QString& oldKey, const QString& key, QMap<QString, QString>& assignments) {
        if (documents.tokens.colors.contains(oldKey)) {
            const QString value = documents.tokens.colors.take(oldKey);
            if (!assignments.contains(key) && !explicitTargets.contains(key))
                assignments.insert(key, value);
        }
    };
    for (const QString& alias : {QStringLiteral("tableHeader.background"), QStringLiteral("header.tertiary"),
                                 QStringLiteral("header.background")})
        migrateToken(alias, QStringLiteral("table.shellBackground"), documents.tokens.colors);
    migrateToken(QStringLiteral("track.background"), QStringLiteral("timeline.trackBackground"), documents.timeline.colors);
    const auto moveVisualAlias = [&](QMap<QString, QString>& from, const QString& key,
                                     QMap<QString, QString>& to, const QString& dest) {
        if (!from.contains(key))
            return;
        const QString value = from.take(key);
        if (!to.contains(dest) && !explicitTargets.contains(dest))
            to.insert(dest, value);
    };
    if (defaultRoles)
    {
        const auto lift = [&](QMap<QString, QString>& from, const QString& key) {
            if (!from.contains(key))
                return;
            const QString value = from.take(key);
            if (!documents.tokens.colors.contains(key) && !documents.tokens.sources.contains(key))
                documents.tokens.colors.insert(key, value);
        };
        lift(documents.nodeGraph.colors, QStringLiteral("nodeGraph.node.shadow"));
        lift(documents.nodeGraph.colors, QStringLiteral("nodeGraph.pin.audio"));
        lift(documents.blueprint.colors, QStringLiteral("blueprint.containment"));
        lift(documents.blueprint.colors, QStringLiteral("blueprint.nodePort"));
        lift(documents.curve.colors, QStringLiteral("curve.lassoFill"));
    }
    else
    {
        for (const auto& [oldKey, roleKeys] : renamedStudioColorTokens())
            migrateToken(oldKey, renamedStudioColorTargets(oldKey).first(), documents.tokens.colors);
        moveVisualAlias(documents.curve.colors, QStringLiteral("curve.lassoFill"),
                        documents.tokens.colors, QStringLiteral("interaction.lasso"));
        migrateToken(QStringLiteral("component.background"), QStringLiteral("input.background"), documents.tokens.colors);
        migrateToken(QStringLiteral("component.border"), QStringLiteral("input.border"), documents.tokens.colors);
        migrateToken(QStringLiteral("status.info"), QStringLiteral("state.marked"), documents.tokens.colors);
        migrateToken(QStringLiteral("status.stop"), QStringLiteral("state.stop"), documents.tokens.colors);
        moveVisualAlias(documents.nodeGraph.colors, QStringLiteral("nodeGraph.node.shadow"),
                        documents.blueprint.colors, QStringLiteral("blueprint.shadow"));
        moveVisualAlias(documents.nodeGraph.colors, QStringLiteral("nodeGraph.pin.audio"),
                        documents.blueprint.colors, QStringLiteral("blueprint.nodePortBackground"));
        moveVisualAlias(documents.blueprint.colors, QStringLiteral("blueprint.containment"),
                        documents.blueprint.colors, QStringLiteral("blueprint.connection"));
        moveVisualAlias(documents.blueprint.colors, QStringLiteral("blueprint.nodePort"),
                        documents.blueprint.colors, QStringLiteral("blueprint.nodePortBackground"));
        moveVisualAlias(documents.tokens.colors, QStringLiteral("nodeGraph.node.shadow"),
                        documents.blueprint.colors, QStringLiteral("blueprint.shadow"));
        moveVisualAlias(documents.tokens.colors, QStringLiteral("nodeGraph.pin.audio"),
                        documents.blueprint.colors, QStringLiteral("blueprint.nodePortBackground"));
        moveVisualAlias(documents.tokens.colors, QStringLiteral("blueprint.containment"),
                        documents.blueprint.colors, QStringLiteral("blueprint.connection"));
        moveVisualAlias(documents.tokens.colors, QStringLiteral("blueprint.nodePort"),
                        documents.blueprint.colors, QStringLiteral("blueprint.nodePortBackground"));
    }

    for (auto assetIt = documents.assets.assets.begin();
         assetIt != documents.assets.assets.end(); ++assetIt)
    {
        if (!isStableId(assetIt.key()))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::InvalidValue,
                prefix + package.manifest.entries.assetMap,
                QStringLiteral("$.assets.") + assetIt.key(),
                QStringLiteral("Logical asset ID is not stable.")));
            return std::nullopt;
        }
        for (qsizetype index = 0; index < assetIt->sources.size(); ++index)
        {
            auto& source = assetIt->sources[index];
            const QString path = QStringLiteral("$.assets.") + assetIt.key()
                + QStringLiteral(".sources[") + QString::number(index)
                + QStringLiteral("].path");
            const auto normalized = constrainedPath(
                package.root, source.path, false,
                prefix + package.manifest.entries.assetMap, path, diagnostics);
            if (!normalized)
                return std::nullopt;
            source.path = package.manifest.id + QLatin1Char('/') + *normalized;
        }
    }
    return documents;
}

template<typename T>
bool assignNumber(T& destination, double value)
{
    if (!std::isfinite(value) || value < -4096.0 || value > 4096.0)
        return false;
    if constexpr (std::is_integral_v<T>)
    {
        if (std::floor(value) != value)
            return false;
    }
    destination = static_cast<T>(value);
    return true;
}

template<typename Snapshot>
auto tokenColorSlot(const QString& key, Snapshot& theme)
    -> decltype(&theme.ui.colors.activated)
{
#define COLOR_SLOT(name, field) \
    if (key == QStringLiteral(name)) return &theme.field
    COLOR_SLOT("workspace.background", ui.colors.workspaceBackground);
    COLOR_SLOT("input.background", ui.colors.inputBackground);
    COLOR_SLOT("dropdown.background", ui.colors.dropdownBackground);
    COLOR_SLOT("popup.background", ui.colors.popupBackground);
    COLOR_SLOT("text.secondary", ui.colors.textSecondary);
    COLOR_SLOT("text.title", ui.colors.textTitle);
    COLOR_SLOT("qtPalette.window", qtPalette.window);
    COLOR_SLOT("qtPalette.windowText", qtPalette.windowText);
    COLOR_SLOT("qtPalette.base", qtPalette.base);
    COLOR_SLOT("qtPalette.alternateBase", qtPalette.alternateBase);
    COLOR_SLOT("qtPalette.toolTipBase", qtPalette.toolTipBase);
    COLOR_SLOT("qtPalette.toolTipText", qtPalette.toolTipText);
    COLOR_SLOT("qtPalette.text", qtPalette.text);
    COLOR_SLOT("qtPalette.placeholderText", qtPalette.placeholderText);
    COLOR_SLOT("qtPalette.button", qtPalette.button);
    COLOR_SLOT("qtPalette.buttonText", qtPalette.buttonText);
    COLOR_SLOT("qtPalette.brightText", qtPalette.brightText);
    COLOR_SLOT("qtPalette.link", qtPalette.link);
    COLOR_SLOT("qtPalette.accent", qtPalette.accent);
    COLOR_SLOT("qtPalette.highlight", qtPalette.highlight);
    COLOR_SLOT("qtPalette.highlightedText", qtPalette.highlightedText);
    COLOR_SLOT("qtPalette.light", qtPalette.light);
    COLOR_SLOT("qtPalette.dark", qtPalette.dark);
    COLOR_SLOT("qtPalette.mid", qtPalette.mid);
    COLOR_SLOT("qtAds.chromeBackground", thirdParty.qtAds.chromeBackground);
    COLOR_SLOT("qtAds.activeTabAccent", thirdParty.qtAds.activeTabAccent);
    COLOR_SLOT("state.activated", ui.colors.activated);
    COLOR_SLOT("state.marked", ui.colors.marked);
    COLOR_SLOT("state.stop", ui.colors.stop);
    COLOR_SLOT("state.activatedText", ui.colors.activatedText);
    COLOR_SLOT("text.primary", ui.colors.textPrimary);
    COLOR_SLOT("state.disabledOverlay", ui.colors.disabledOverlay);
    COLOR_SLOT("palette.categorical0", ui.colors.categoricalPalette[0]);
    COLOR_SLOT("palette.categorical1", ui.colors.categoricalPalette[1]);
    COLOR_SLOT("palette.categorical2", ui.colors.categoricalPalette[2]);
    COLOR_SLOT("palette.categorical3", ui.colors.categoricalPalette[3]);
    COLOR_SLOT("palette.categorical4", ui.colors.categoricalPalette[4]);
    COLOR_SLOT("palette.categorical5", ui.colors.categoricalPalette[5]);
    COLOR_SLOT("palette.categorical6", ui.colors.categoricalPalette[6]);
    COLOR_SLOT("interaction.hover", ui.colors.hoverOverlay);
    COLOR_SLOT("interaction.selected", ui.colors.selectedBackground);
    COLOR_SLOT("interaction.dropTarget", ui.colors.dropTargetOverlay);
    COLOR_SLOT("interaction.highlightFirst", ui.colors.highlightFirst);
    COLOR_SLOT("interaction.highlightSecond", ui.colors.highlightSecond);
    COLOR_SLOT("interaction.bloom", ui.colors.bloom);
    COLOR_SLOT("interaction.lasso", ui.colors.lasso);
    COLOR_SLOT("border.layout", ui.colors.borderPanel);
    COLOR_SLOT("border.container", ui.colors.borderZone);
    COLOR_SLOT("input.border", ui.colors.inputBorder);
    COLOR_SLOT("dropdown.border", ui.colors.dropdownBorder);
    COLOR_SLOT("border.tick", ui.colors.borderTick);
    COLOR_SLOT("status.success", ui.colors.success);
    COLOR_SLOT("status.warning", ui.colors.warning);
    COLOR_SLOT("status.error", ui.colors.error);
    COLOR_SLOT("status.play", ui.colors.play);
    COLOR_SLOT("tool.play", ui.colors.toolPlay);
    COLOR_SLOT("tool.stop", ui.colors.toolStop);
    COLOR_SLOT("tool.reset", ui.colors.toolReset);
    COLOR_SLOT("tool.lockAudition", ui.colors.toolLockAudition);
    COLOR_SLOT("tool.remote", ui.colors.toolRemote);
    COLOR_SLOT("tool.capture", ui.colors.toolCapture);
    COLOR_SLOT("tool.original", ui.colors.toolOriginal);
    COLOR_SLOT("tool.converted", ui.colors.toolConverted);
    COLOR_SLOT("component.sliderTrack", ui.colors.sliderTrack);
    COLOR_SLOT("component.scrollbarThumb", ui.colors.scrollbarThumb);
    COLOR_SLOT("component.scrollbarTrack", ui.colors.scrollbarTrack);
    COLOR_SLOT("component.sliderFillStart", ui.colors.sliderFillStart);
    COLOR_SLOT("component.sliderFill", ui.colors.sliderFill);
    COLOR_SLOT("component.sliderThumb", ui.colors.sliderThumb);
    COLOR_SLOT("button.background", ui.colors.buttonBackground);
    COLOR_SLOT("button.border", ui.colors.buttonBorder);
    COLOR_SLOT("panel.background", ui.colors.panelBackground);
    COLOR_SLOT("content.background", ui.colors.contentBackground);
    COLOR_SLOT("container.fieldsBackground", ui.colors.fieldsBackground);
    COLOR_SLOT("container.canvasBackground", ui.colors.canvasBackground);
    COLOR_SLOT("shell.headerBackground", ui.colors.shellHeaderBackground);
    COLOR_SLOT("dock.headerBackground", ui.colors.dockHeaderBackground);
    COLOR_SLOT("toolbar.background", ui.colors.toolbarBackground);
    COLOR_SLOT("toolbar.control.background", ui.colors.toolbarControlBackground);
    COLOR_SLOT("toolbar.control.border", ui.colors.toolbarControlBorder);
    COLOR_SLOT("toolbar.overlineFirst", ui.colors.toolbarOverlineFirst);
    COLOR_SLOT("toolbar.overlineSecond", ui.colors.toolbarOverlineSecond);
    COLOR_SLOT("shell.footerBackground", ui.colors.shellFooterBackground);
    COLOR_SLOT("header.primary", ui.colors.primaryHeaderBackground);
    COLOR_SLOT("header.secondary", ui.colors.secondaryHeaderBackground);
    COLOR_SLOT("table.shellBackground", ui.colors.tableShellBackground);
    COLOR_SLOT("table.contentBackground", ui.colors.tableContentBackground);
    COLOR_SLOT("table.border", ui.colors.tableBorder);
#undef COLOR_SLOT
    return nullptr;
}

bool applyTokenColor(const QString& key, const QColor& value, ThemeSnapshot& theme)
{
    if (auto* color = tokenColorSlot(key, theme))
    {
        *color = value;
        return true;
    }
    return false;
}

template<typename Snapshot>
auto curveColorSlot(const QString& key, Snapshot& theme)
    -> decltype(&theme.ui.colors.activated)
{
#define COLOR_SLOT(name, field) \
    if (key == QStringLiteral(name)) return &theme.field
    COLOR_SLOT("curve.canvasBackground", domains.curve.colors.canvasBackground);
    COLOR_SLOT("curve.canvasBorder", domains.curve.colors.canvasBorder);
    COLOR_SLOT("curve.plotBackground", domains.curve.colors.plotBackground);
    COLOR_SLOT("curve.grid", domains.curve.colors.grid);
    COLOR_SLOT("curve.plotBorder", domains.curve.colors.plotBorder);
    COLOR_SLOT("curve.rulerBackground", domains.curve.colors.rulerBackground);
    COLOR_SLOT("curve.axisText", domains.curve.colors.axisText);
    COLOR_SLOT("curve.handleLine", domains.curve.colors.handleLine);
    COLOR_SLOT("curve.handleBorder", domains.curve.colors.handleBorder);
    COLOR_SLOT("curve.handleActiveBorder", domains.curve.colors.handleActiveBorder);
    COLOR_SLOT("curve.handleFill", domains.curve.colors.handleFill);
    COLOR_SLOT("curve.handleActiveFill", domains.curve.colors.handleActiveFill);
    COLOR_SLOT("curve.pointBorder", domains.curve.colors.pointBorder);
    COLOR_SLOT("curve.pointSelectedBorder", domains.curve.colors.pointSelectedBorder);
    COLOR_SLOT("curve.pointSelectedFill", domains.curve.colors.pointSelectedFill);
    COLOR_SLOT("curve.readoutBackground", domains.curve.colors.readoutBackground);
    COLOR_SLOT("curve.readoutText", domains.curve.colors.readoutText);
    COLOR_SLOT("curve.attenuationVolume", domains.curve.colors.attenuationVolume);
    COLOR_SLOT("curve.attenuationPitch", domains.curve.colors.attenuationPitch);
    COLOR_SLOT("curve.gridFade", domains.curve.colors.gridFade);
    COLOR_SLOT("curve.crosshair", domains.curve.colors.crosshair);
    COLOR_SLOT("curve.playhead", domains.curve.colors.playhead);
#undef COLOR_SLOT
    return nullptr;
}

bool applyCurveColor(const QString& key, const QColor& value, ThemeSnapshot& theme)
{
    if (auto* color = curveColorSlot(key, theme))
    {
        *color = value;
        return true;
    }
    return false;
}

bool applyCurveMetric(const QString& key, double value, ThemeSnapshot& theme)
{
    if (key == QStringLiteral("curve.discreteGuideAlpha"))
        return assignNumber(theme.domains.curve.metrics.discreteGuideAlpha, value);
    return false;
}

template<typename Snapshot>
auto waveformColorSlot(const QString& key, Snapshot& theme)
    -> decltype(&theme.ui.colors.activated)
{
#define COLOR_SLOT(name, field) \
    if (key == QStringLiteral(name)) return &theme.field
    COLOR_SLOT("waveform.rulerBackground", domains.waveform.rulerBackground);
    COLOR_SLOT("waveform.timeRulerBackground", domains.waveform.timeRulerBackground);
    COLOR_SLOT("waveform.rulerTick", domains.waveform.rulerTick);
    COLOR_SLOT("waveform.canvasBackground", domains.waveform.canvasBackground);
    COLOR_SLOT("waveform.border", domains.waveform.border);
    COLOR_SLOT("waveform.grid", domains.waveform.grid);
    COLOR_SLOT("waveform.dbScale.grid", domains.waveform.dbScale.grid);
    COLOR_SLOT("waveform.dbScale.label", domains.waveform.dbScale.label);
    COLOR_SLOT("waveform.trimHandle", domains.waveform.trimHandle);
    COLOR_SLOT("waveform.fadeHandle", domains.waveform.fadeHandle);
    COLOR_SLOT("waveform.static.quiet", domains.waveform.staticMode.quiet);
    COLOR_SLOT("waveform.static.peak", domains.waveform.staticMode.peak);
    COLOR_SLOT("waveform.splitStereo.divider", domains.waveform.splitStereo.divider);
    COLOR_SLOT("waveform.splitStereo.label", domains.waveform.splitStereo.label);
#undef COLOR_SLOT
    return nullptr;
}

bool applyWaveformColor(const QString& key, const QColor& value, ThemeSnapshot& theme)
{
    if (auto* color = waveformColorSlot(key, theme))
    {
        *color = value;
        return true;
    }
    return false;
}

bool applyWaveformMetric(const QString& key,
                         double value,
                         ThemeSnapshot& theme)
{
    auto& waveform = theme.domains.waveform;
#define WAVEFORM_METRIC(name, field)                                            \
    if (key == QStringLiteral("waveform." name))                               \
        return assignNumber(waveform.field, value)
    WAVEFORM_METRIC("static.accentQuietAlpha", staticMode.accentQuietAlpha);
    WAVEFORM_METRIC("static.accentPeakAlpha", staticMode.accentPeakAlpha);
#undef WAVEFORM_METRIC
    const struct ArrayBinding
    {
        QString prefix;
        float* values;
        int count;
    } arrays[] = {
        {QStringLiteral("waveform.colorMap.offset"),
         waveform.colorMapMode.offset.data(), 4},
        {QStringLiteral("waveform.colorMap.slope"),
         waveform.colorMapMode.slope.data(), 4}};
    for (const auto& binding : arrays)
    {
        if (!key.startsWith(binding.prefix))
            continue;
        bool ok = false;
        const int index = key.sliced(binding.prefix.size()).toInt(&ok);
        if (ok && index >= 0 && index < binding.count)
            return assignNumber(binding.values[index], value);
    }
    return false;
}

template<typename Snapshot>
auto meterColorSlot(const QString& key, Snapshot& theme)
    -> decltype(&theme.ui.colors.activated)
{
#define COLOR_SLOT(name, field) \
    if (key == QStringLiteral(name)) return &theme.field
    COLOR_SLOT("meter.rulerBackground", domains.meter.rulerBackground);
    COLOR_SLOT("meter.interaction.crosshair", domains.meter.interaction.colors.crosshair);
    COLOR_SLOT("meter.interaction.readoutBackground", domains.meter.interaction.colors.readoutBackground);
    COLOR_SLOT("meter.interaction.readoutText", domains.meter.interaction.colors.readoutText);
    COLOR_SLOT("meter.peakMeter.canvasBackground", domains.meter.peakMeter.colors.canvasBackground);
    COLOR_SLOT("meter.peakMeter.trackBackground", domains.meter.peakMeter.colors.trackBackground);
    COLOR_SLOT("meter.peakMeter.grid", domains.meter.peakMeter.colors.grid);
    COLOR_SLOT("meter.peakMeter.tickText", domains.meter.peakMeter.colors.tickText);
    COLOR_SLOT("meter.peakMeter.label", domains.meter.peakMeter.colors.label);
    COLOR_SLOT("meter.spectrum.canvasBackground", domains.meter.spectrumMeter.colors.canvasBackground);
    COLOR_SLOT("meter.spectrum.horizontalGrid", domains.meter.spectrumMeter.colors.horizontalGrid);
    COLOR_SLOT("meter.spectrum.verticalGrid", domains.meter.spectrumMeter.colors.verticalGrid);
    COLOR_SLOT("meter.spectrum.axisText", domains.meter.spectrumMeter.colors.axisText);
    COLOR_SLOT("meter.spectrogram.canvasBackground", domains.meter.spectrogramMeter.colors.canvasBackground);
    COLOR_SLOT("meter.spectrogram.grid", domains.meter.spectrogramMeter.colors.grid);
    COLOR_SLOT("meter.spectrogram.axisText", domains.meter.spectrogramMeter.colors.axisText);
    COLOR_SLOT("meter.interaction.accentGuide", domains.meter.interaction.colors.accentGuide);
    COLOR_SLOT("meter.peakMeter.gradientError", domains.meter.peakMeter.colors.gradientError);
    COLOR_SLOT("meter.peakMeter.gradientWarning", domains.meter.peakMeter.colors.gradientWarning);
    COLOR_SLOT("meter.peakMeter.gradientAccent", domains.meter.peakMeter.colors.gradientAccent);
    COLOR_SLOT("meter.peakMeter.holdLine", domains.meter.peakMeter.colors.holdLine);
    COLOR_SLOT("meter.spectrum.gradientLow", domains.meter.spectrumMeter.colors.gradientLow);
    COLOR_SLOT("meter.spectrum.gradientHigh", domains.meter.spectrumMeter.colors.gradientHigh);
    COLOR_SLOT("meter.spectrum.peakLine", domains.meter.spectrumMeter.colors.peakLine);
    COLOR_SLOT("meter.spectrogram.gradientLow", domains.meter.spectrogramMeter.colors.gradientLow);
    COLOR_SLOT("meter.spectrogram.gradientLowerMiddle", domains.meter.spectrogramMeter.colors.gradientLowerMiddle);
    COLOR_SLOT("meter.spectrogram.gradientMiddle", domains.meter.spectrogramMeter.colors.gradientMiddle);
    COLOR_SLOT("meter.spectrogram.gradientUpperMiddle", domains.meter.spectrogramMeter.colors.gradientUpperMiddle);
    COLOR_SLOT("meter.spectrogram.gradientHigh", domains.meter.spectrogramMeter.colors.gradientHigh);
#undef COLOR_SLOT
    return nullptr;
}

bool applyMeterColor(const QString& key, const QColor& value, ThemeSnapshot& theme)
{
    if (auto* color = meterColorSlot(key, theme))
    {
        *color = value;
        return true;
    }
    return false;
}

bool applyMeterMetric(const QString& key, double value, ThemeSnapshot& theme)
{
    auto& meter = theme.domains.meter;
#define METER_METRIC(name, field)                                               \
    if (key == QStringLiteral("meter." name))                                  \
        return assignNumber(meter.field, value)
    METER_METRIC("peakMeter.gradientErrorStop", peakMeter.metrics.gradientErrorStop);
    METER_METRIC("peakMeter.gradientWarningStop", peakMeter.metrics.gradientWarningStop);
    METER_METRIC("peakMeter.gradientAccentStop", peakMeter.metrics.gradientAccentStop);
    METER_METRIC("spectrum.fillTopStop", spectrumMeter.metrics.fillTopStop);
    METER_METRIC("spectrum.fillUpperMiddleStop", spectrumMeter.metrics.fillUpperMiddleStop);
    METER_METRIC("spectrum.fillLowerMiddleStop", spectrumMeter.metrics.fillLowerMiddleStop);
    METER_METRIC("spectrum.fillBottomStop", spectrumMeter.metrics.fillBottomStop);
#undef METER_METRIC
    return false;
}

template<typename Snapshot>
auto domainColorSlot(const QString& key, Snapshot& theme)
    -> decltype(&theme.ui.colors.activated)
{
#define COLOR_SLOT(name, field) \
    if (key == QStringLiteral(name)) return &theme.field
    COLOR_SLOT("nodeGraph.node.bodyNormal", domains.nodeGraphNode.bodyNormal);
    COLOR_SLOT("nodeGraph.node.headerBackground", domains.nodeGraphNode.headerBackground);
    COLOR_SLOT("nodeGraph.node.titleText", domains.nodeGraphNode.titleText);
    COLOR_SLOT("nodeGraph.node.contentLabel", domains.nodeGraphNode.contentLabel);
    COLOR_SLOT("nodeGraph.node.contentValue", domains.nodeGraphNode.contentValue);
    COLOR_SLOT("blueprint.edgeLabelText", domains.blueprint.edgeLabelText);
    COLOR_SLOT("blueprint.canvasBackground", domains.blueprint.canvasBackground);
    COLOR_SLOT("blueprint.gridDot", domains.blueprint.gridDot);
    COLOR_SLOT("blueprint.nodeBorder", domains.blueprint.nodeBorder);
    COLOR_SLOT("blueprint.nodeSelectedFirst", domains.blueprint.nodeSelectedFirst);
    COLOR_SLOT("blueprint.nodeSelectedSecond", domains.blueprint.nodeSelectedSecond);
    COLOR_SLOT("blueprint.nodeShellBackground", domains.blueprint.nodeShellBackground);
    COLOR_SLOT("blueprint.nodePortBackground", domains.blueprint.nodePortBackground);
    COLOR_SLOT("blueprint.nodePortForeground", domains.blueprint.nodePortForeground);
    COLOR_SLOT("blueprint.connection", domains.blueprint.connection);
    COLOR_SLOT("blueprint.selected", domains.blueprint.selected);
    COLOR_SLOT("blueprint.shadow", domains.blueprint.shadow);
    COLOR_SLOT("timeline.entry", domains.timeline.entry);
    COLOR_SLOT("timeline.exit", domains.timeline.exit);
    COLOR_SLOT("timeline.border", domains.timeline.border);
    COLOR_SLOT("timeline.grid", domains.timeline.grid);
    COLOR_SLOT("timeline.rulerBackground", domains.timeline.rulerBackground);
    COLOR_SLOT("timeline.rulerMajorBackground", domains.timeline.rulerMajorBackground);
    COLOR_SLOT("timeline.rulerMinorBackground", domains.timeline.rulerMinorBackground);
    COLOR_SLOT("timeline.trackBackground", domains.timeline.trackBackground);
    COLOR_SLOT("timeline.trackHeaderBackground", domains.timeline.trackHeaderBackground);
    COLOR_SLOT("timeline.clip", domains.timeline.clip);
    COLOR_SLOT("timeline.emergenceMarker", domains.timeline.emergenceMarker);
    COLOR_SLOT("timeline.unavailableOverlay", domains.timeline.unavailableOverlay);
    COLOR_SLOT("timeline.unavailableText", domains.timeline.unavailableText);
    COLOR_SLOT("timeline.outOfSpanVeil", domains.timeline.outOfSpanVeil);
    COLOR_SLOT("music.beatGridMajor", domains.music.beatGridMajor);
    COLOR_SLOT("music.beatGridMinor", domains.music.beatGridMinor);
    COLOR_SLOT("music.cursor", domains.music.cursor);
    COLOR_SLOT("log.category", domains.log.category);
    COLOR_SLOT("log.debug", domains.log.debug);
    COLOR_SLOT("log.info", domains.log.info);
    COLOR_SLOT("log.warning", domains.log.warning);
    COLOR_SLOT("log.error", domains.log.error);
    COLOR_SLOT("log.critical", domains.log.critical);
    COLOR_SLOT("ai.brandAccent", domains.ai.brandAccent);
#undef COLOR_SLOT
    return nullptr;
}

bool applyDomainColor(const QString& key, const QColor& value, ThemeSnapshot& theme)
{
    if (auto* color = domainColorSlot(key, theme))
    {
        *color = value;
        return true;
    }
    return false;
}

template<typename Snapshot>
auto themeColorSlot(const QString& key, Snapshot& theme)
    -> decltype(&theme.ui.colors.activated)
{
    if (auto* color = tokenColorSlot(key, theme)) return color;
    if (auto* color = curveColorSlot(key, theme)) return color;
    if (auto* color = waveformColorSlot(key, theme)) return color;
    if (auto* color = meterColorSlot(key, theme)) return color;
    return domainColorSlot(key, theme);
}

bool applyNoDomainMetric(const QString&, double, ThemeSnapshot&)
{
    return false;
}

using ColorApplier = bool (*)(const QString&, const QColor&, ThemeSnapshot&);
using MetricApplier = bool (*)(const QString&, double, ThemeSnapshot&);

bool applyDomainColorForPrefix(const QString& prefix,
                               const QString& key,
                               const QColor& value,
                               ThemeSnapshot& theme)
{
    if (!key.startsWith(prefix + QLatin1Char('.')))
        return false;
    return applyDomainColor(key, value, theme);
}

#define DOMAIN_COLOR_APPLIER(name, Name)                                         \
    bool apply##Name##Color(const QString& key, const QColor& value,              \
                            ThemeSnapshot& theme)                                 \
    {                                                                             \
        return applyDomainColorForPrefix(QStringLiteral(#name), key, value,       \
                                         theme);                                  \
    }
DOMAIN_COLOR_APPLIER(nodeGraph, NodeGraph)
DOMAIN_COLOR_APPLIER(blueprint, Blueprint)
DOMAIN_COLOR_APPLIER(timeline, Timeline)
DOMAIN_COLOR_APPLIER(music, Music)
DOMAIN_COLOR_APPLIER(log, Log)
DOMAIN_COLOR_APPLIER(ai, Ai)
#undef DOMAIN_COLOR_APPLIER

bool metricValueWithinBounds(const QString& key, double value)
{
    if (!std::isfinite(value) || value < -4096.0 || value > 4096.0)
        return false;
    const QString lower = key.toLower();
    if (lower.endsWith(QStringLiteral("stop")))
        return value >= 0.0 && value <= 1.0;
    if (lower.endsWith(QStringLiteral("ratio"))
        || lower.endsWith(QStringLiteral("scale")))
        return value >= 0.0 && value <= 4.0;
    if (lower.endsWith(QStringLiteral("alpha")))
        return value >= 0.0 && value <= 255.0;
    const QStringList nonNegativeTerms{
        QStringLiteral("width"), QStringLiteral("height"),
        QStringLiteral("radius"), QStringLiteral("count"),
        QStringLiteral("segments"), QStringLiteral("padding"),
        QStringLiteral("gap"), QStringLiteral("inset")};
    for (const QString& term : nonNegativeTerms)
    {
        if (lower.contains(term) && value < 0.0)
            return false;
    }
    return true;
}

bool applySemanticDocument(const ThemeVisualDto& document,
                           const QString& file,
                           ColorApplier colorApplier,
                           MetricApplier metricApplier,
                           ThemeSnapshot& theme,
                           QList<ThemePackageDiagnostic>& diagnostics)
{
    for (auto it = document.colors.constBegin(); it != document.colors.constEnd(); ++it)
    {
        const QColor color(it.value());
        const QString path = QStringLiteral("$.colors.") + it.key();
        if (!color.isValid())
        {
            diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidColor,
                                          file, path,
                                          QStringLiteral("Invalid color value.")));
            return false;
        }
        if (!colorApplier(it.key(), color, theme))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownSemanticKey, file, path,
                QStringLiteral("Unknown visual color key.")));
            return false;
        }
    }
    for (auto it = document.metrics.constBegin(); it != document.metrics.constEnd(); ++it)
    {
        const QString path = QStringLiteral("$.metrics.") + it.key();
        ThemeSnapshot probe = theme;
        if (!metricApplier(it.key(), 1.0, probe))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownSemanticKey, file, path,
                QStringLiteral("Unknown visual metric key.")));
            return false;
        }
        if (!metricValueWithinBounds(it.key(), it.value())
            || !metricApplier(it.key(), it.value(), theme))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::MetricOutOfRange, file, path,
                QStringLiteral("Visual metric value is out of range.")));
            return false;
        }
    }
    return true;
}

bool applyPresenterSelections(
    const ThemePresenterMapDto& presenters,
    const DiscoveredPackage& package,
    ThemeSnapshot& theme,
    QList<ThemePackageDiagnostic>& diagnostics)
{
    if (presenters.contexts.isEmpty())
        return true;
    const QString file = package.displayRoot + QLatin1Char('/')
        + package.manifest.entries.presenters.value_or(
            QStringLiteral("presenters.json"));
    for (auto it = presenters.contexts.constBegin();
         it != presenters.contexts.constEnd(); ++it)
    {
        const QString path = QStringLiteral("$.contexts.") + it.key();
        const auto context = parseParameterPresenterContext(it.key());
        if (!context)
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownSemanticKey, file, path,
                QStringLiteral("Unknown parameter presenter context.")));
            return false;
        }
        const auto presenter = parseParameterPresenterId(it.value());
        if (!presenter)
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::InvalidValue, file, path,
                QStringLiteral("Unknown built-in parameter presenter ID.")));
            return false;
        }
        if (!parameterPresenterSupportsContext(*presenter, *context))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::InvalidValue, file, path,
                QStringLiteral("Presenter does not support this context.")));
            return false;
        }
        auto& selection = theme.ui.parameterPresenters;
        switch (*context)
        {
            case ParameterPresenterContext::InspectorFloat:
                selection.inspectorFloat = *presenter;
                break;
            case ParameterPresenterContext::EffectParameter:
                selection.effectParameter = *presenter;
                break;
        }
    }
    return true;
}

bool applyRecipeSelections(
    const ThemeRecipeMapDto& recipes,
    const DiscoveredPackage& package,
    const ThemeAssetMapDto& mergedAssets,
    ThemeSnapshot& theme,
    QList<ThemePackageDiagnostic>& diagnostics)
{
    if (recipes.recipes.isEmpty())
        return true;
    const QString file = package.displayRoot + QLatin1Char('/')
        + package.manifest.entries.recipes.value_or(
            QStringLiteral("recipes.json"));
    QSet<QString> keys;
    for (qsizetype recipeIndex = 0; recipeIndex < recipes.recipes.size();
         ++recipeIndex)
    {
        const ThemeComponentRecipeDto& source = recipes.recipes.at(recipeIndex);
        const QString recipePath = QStringLiteral("$.recipes[")
            + QString::number(recipeIndex) + QLatin1Char(']');
        const auto host = parseComponentRecipeHost(source.host);
        if (!host)
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownRecipeHost, file,
                recipePath + QStringLiteral(".host"),
                QStringLiteral("Unknown component recipe host.")));
            return false;
        }
        const auto breakpoint = parseComponentRecipeBreakpoint(
            source.breakpoint);
        if (!breakpoint)
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::InvalidValue, file,
                recipePath + QStringLiteral(".breakpoint"),
                QStringLiteral("Unsupported component recipe breakpoint.")));
            return false;
        }
        const auto variant = parseComponentRecipeVariant(source.variant);
        if (!variant || !componentRecipeVariantSupportsHost(*variant, *host))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnsupportedRecipeVariant, file,
                recipePath + QStringLiteral(".variant"),
                QStringLiteral("Variant does not support this component host.")));
            return false;
        }
        const QString key = componentRecipeKey(*host, *breakpoint);
        if (keys.contains(key))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::DuplicateRecipe, file, recipePath,
                QStringLiteral("Host and breakpoint recipe is duplicated.")));
            return false;
        }
        keys.insert(key);

        ComponentRecipe recipe;
        recipe.host = *host;
        recipe.breakpoint = *breakpoint;
        recipe.variant = *variant;
        QSet<ComponentRecipeSlotId> seenSlots;
        for (qsizetype slotIndex = 0; slotIndex < source.items.size();
             ++slotIndex)
        {
            const ThemeRecipeSlotDto& sourceSlot = source.items.at(slotIndex);
            const QString slotPath = recipePath + QStringLiteral(".slots[")
                + QString::number(slotIndex) + QLatin1Char(']');
            const auto slotId = parseComponentRecipeSlot(sourceSlot.id);
            if (!slotId || !componentRecipeHostSupportsSlot(*host, *slotId))
            {
                diagnostics.append(diagnostic(
                    ThemePackageErrorCode::UnknownRecipeSlot, file,
                    slotPath + QStringLiteral(".id"),
                    QStringLiteral("Slot is not public for this component host.")));
                return false;
            }
            if (seenSlots.contains(*slotId))
            {
                diagnostics.append(diagnostic(
                    ThemePackageErrorCode::DuplicateRecipeSlot, file,
                    slotPath + QStringLiteral(".id"),
                    QStringLiteral("Recipe slot is duplicated.")));
                return false;
            }
            seenSlots.insert(*slotId);

            const int minimum = sourceSlot.minimum.value_or(-1);
            const int preferred = sourceSlot.preferred.value_or(-1);
            const int maximum = sourceSlot.maximum.value_or(-1);
            if (minimum < -1 || preferred < -1 || maximum < -1
                || minimum > 4096 || preferred > 4096 || maximum > 4096
                || (minimum >= 0 && preferred >= 0 && minimum > preferred)
                || (preferred >= 0 && maximum >= 0 && preferred > maximum)
                || (minimum >= 0 && maximum >= 0 && minimum > maximum))
            {
                diagnostics.append(diagnostic(
                    ThemePackageErrorCode::RecipeSizeConflict, file, slotPath,
                    QStringLiteral("Slot size constraints conflict.")));
                return false;
            }
            const auto alignment = parseComponentRecipeAlignment(
                sourceSlot.alignment);
            if (!alignment)
            {
                diagnostics.append(diagnostic(
                    ThemePackageErrorCode::InvalidValue, file,
                    slotPath + QStringLiteral(".alignment"),
                    QStringLiteral("Unsupported slot alignment.")));
                return false;
            }

            ComponentRecipeSlot slot;
            slot.id = *slotId;
            slot.visible = sourceSlot.visible;
            slot.minimum = minimum;
            slot.preferred = preferred;
            slot.maximum = maximum;
            slot.alignment = *alignment;
            if (sourceSlot.presenter)
            {
                const auto context = componentRecipePresenterContext(
                    *host, *slotId, *variant);
                const auto presenter = parseParameterPresenterId(
                    *sourceSlot.presenter);
                if (!context || !presenter
                    || !parameterPresenterSupportsContext(*presenter, *context))
                {
                    diagnostics.append(diagnostic(
                        ThemePackageErrorCode::UnsupportedRecipePresenter, file,
                        slotPath + QStringLiteral(".presenter"),
                        QStringLiteral("Presenter does not support this recipe slot.")));
                    return false;
                }
                slot.presenter = *presenter;
            }
            if (sourceSlot.asset)
            {
                if (!isStableId(*sourceSlot.asset)
                    || !mergedAssets.assets.contains(*sourceSlot.asset))
                {
                    diagnostics.append(diagnostic(
                        ThemePackageErrorCode::AssetNotFound, file,
                        slotPath + QStringLiteral(".asset"),
                        QStringLiteral("Recipe asset ID is not present in the merged asset map.")));
                    return false;
                }
                slot.asset = *sourceSlot.asset;
            }
            recipe.items.append(std::move(slot));
        }
        theme.ui.recipes.entries.insert(key, std::move(recipe));
    }
    return true;
}

bool applySemantics(const SemanticDocuments& documents,
                    const DiscoveredPackage& package,
                    const ThemeAssetMapDto& mergedAssets,
                    ThemeSnapshot& theme,
                    QList<ThemePackageDiagnostic>& diagnostics)
{
    const QString prefix = package.displayRoot + QLatin1Char('/');
    const QString tokenFile = prefix + package.manifest.entries.tokens;
    for (auto it = documents.tokens.colors.constBegin();
         it != documents.tokens.colors.constEnd(); ++it)
    {
        const QColor color(it.value());
        const QString path = QStringLiteral("$.colors.") + it.key();
        if (!color.isValid())
        {
            diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidColor,
                                          tokenFile, path,
                                          QStringLiteral("Invalid color value.")));
            return false;
        }
        if (!applyTokenColor(it.key(), color, theme))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownSemanticKey, tokenFile, path,
                QStringLiteral("Unknown token color key.")));
            return false;
        }
    }
    for (auto it = documents.tokens.metrics.constBegin();
         it != documents.tokens.metrics.constEnd(); ++it)
    {
        const QString path = QStringLiteral("$.metrics.") + it.key();
        const auto* token = findThemeMetricToken(it.key());
        if (!token)
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownSemanticKey, tokenFile, path,
                QStringLiteral("Unknown token metric key.")));
            return false;
        }
        if (!token->accepts(it.value()))
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::MetricOutOfRange, tokenFile, path,
                QStringLiteral("Token metric value is out of range.")));
            return false;
        }
        token->setValue(theme.ui.metrics, static_cast<int>(it.value()));
    }

    ThemeVisualDto curve = documents.curve;
    ThemeVisualDto meter = documents.meter;
    ThemeVisualDto waveform = documents.waveform;
    const auto applyDomainVisual = [&](const ThemeVisualDto& document,
                                       const std::optional<QString>& relative,
                                       ColorApplier colorApplier) {
        return applySemanticDocument(document, prefix + relative.value_or(package.manifest.entries.tokens),
                                     colorApplier, applyNoDomainMetric,
                                     theme, diagnostics);
    };

    if (!applySemanticDocument(curve,
                               prefix + package.manifest.entries.visuals.curve,
                               applyCurveColor, applyCurveMetric, theme, diagnostics)
        || !applySemanticDocument(meter,
                                  prefix + package.manifest.entries.visuals.meter,
                                  applyMeterColor, applyMeterMetric, theme, diagnostics)
        || !applySemanticDocument(
            waveform, prefix + package.manifest.entries.visuals.waveform,
            applyWaveformColor, applyWaveformMetric, theme, diagnostics)
        || !applyDomainVisual(documents.nodeGraph,
                              package.manifest.entries.visuals.nodeGraph,
                              applyNodeGraphColor)
        || !applyDomainVisual(documents.blueprint,
                              package.manifest.entries.visuals.blueprint,
                              applyBlueprintColor)
        || !applyDomainVisual(documents.timeline,
                              package.manifest.entries.visuals.timeline,
                              applyTimelineColor)
        || !applyDomainVisual(documents.music,
                              package.manifest.entries.visuals.music,
                              applyMusicColor)
        || !applyDomainVisual(documents.log,
                              package.manifest.entries.visuals.log,
                              applyLogColor)
        || !applyDomainVisual(documents.ai,
                              package.manifest.entries.visuals.ai,
                              applyAiColor)
        || !applyPresenterSelections(documents.presenters, package, theme,
                                     diagnostics)
        || !applyRecipeSelections(documents.recipes, package, mergedAssets,
                                  theme, diagnostics))
        return false;

    for (auto it = documents.tokens.fonts.constBegin();
         it != documents.tokens.fonts.constEnd(); ++it)
    {
        const auto* token = findThemeFontToken(it.key());
        const QString path = QStringLiteral("$.fonts.") + it.key();
        if (!token)
        {
            diagnostics.append(diagnostic(
                ThemePackageErrorCode::UnknownSemanticKey, tokenFile, path,
                QStringLiteral("Unknown font role.")));
            return false;
        }
        if (const char* field = it->invalidField())
        {
            const auto code = QLatin1StringView(field) == QLatin1StringView("family")
                ? ThemePackageErrorCode::InvalidValue : ThemePackageErrorCode::MetricOutOfRange;
            diagnostics.append(diagnostic(code, tokenFile, path + QLatin1Char('.') + QLatin1StringView(field),
                                          QStringLiteral("Font role field is out of range.")));
            return false;
        }
        it->applyTo(theme.ui.typography.*token->member, it->fallbackFamilies);
    }
    deriveThemeMetrics(theme);
    return true;
}

bool validateColorBindings(const QVector<ThemeColorRole>& roles,
                           const ThemeSnapshot& snapshot,
                           const QString& file,
                           QList<ThemePackageDiagnostic>& diagnostics)
{
    QSet<const QColor*> targets;
    for (qsizetype roleIndex = 0; roleIndex < roles.size(); ++roleIndex)
    {
        const auto& role = roles.at(roleIndex);
        for (qsizetype bindingIndex = 0; bindingIndex < role.bindings.size(); ++bindingIndex)
        {
            const auto& binding = role.bindings.at(bindingIndex);
            const QString path = QStringLiteral("$.roles[%1].bindings[%2].target")
                .arg(roleIndex).arg(bindingIndex);
            const auto* target = themeColorSlot(binding.target, snapshot);
            if (!target)
            {
                diagnostics.append(diagnostic(ThemePackageErrorCode::UnknownSemanticKey,
                    file, path, QStringLiteral("Unknown render color target: ") + binding.target));
                return false;
            }
            if (targets.contains(target))
            {
                diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidValue,
                    file, path, QStringLiteral("A render color target can be bound only once.")));
                return false;
            }
            targets.insert(target);
        }
    }
    return true;
}

QMap<QString, QString> inheritedColorSources(const SemanticDocuments& documents,
                                            const QVector<ThemeColorRole>& roles)
{
    QSet<QString> bound;
    for (const auto& role : roles)
        for (const auto& binding : role.bindings)
            bound.insert(binding.target);
    const auto declared = [&](const QString& key) {
        return bound.contains(key) || documents.tokens.colors.contains(key)
            || documents.log.colors.contains(key) || documents.timeline.colors.contains(key)
            || documents.waveform.colors.contains(key) || documents.blueprint.colors.contains(key)
            || documents.nodeGraph.colors.contains(key)
            || documents.curve.colors.contains(key) || documents.meter.colors.contains(key);
    };
    QMap<QString, QString> sources;
    const auto inherit = [&](const QString& target, const QString& source) {
        if (!declared(target) && !sources.contains(target) && declared(source))
            sources.insert(target, source);
    };
    inherit(QStringLiteral("state.marked"), QStringLiteral("status.info"));
    inherit(QStringLiteral("component.sliderTrack"), QStringLiteral("input.background"));
    inherit(QStringLiteral("component.sliderTrack"), QStringLiteral("component.background"));
    inherit(QStringLiteral("component.scrollbarThumb"), QStringLiteral("border.layout"));
    inherit(QStringLiteral("border.container"), QStringLiteral("border.layout"));
    inherit(QStringLiteral("table.border"), QStringLiteral("input.border"));
    inherit(QStringLiteral("table.border"), QStringLiteral("component.border"));
    inherit(QStringLiteral("container.fieldsBackground"), QStringLiteral("content.background"));
    inherit(QStringLiteral("component.sliderFill"), QStringLiteral("state.activated"));
    inherit(QStringLiteral("component.sliderFillStart"), QStringLiteral("component.sliderFill"));
    inherit(QStringLiteral("component.sliderThumb"), QStringLiteral("component.scrollbarThumb"));
    inherit(QStringLiteral("button.background"), QStringLiteral("input.background"));
    inherit(QStringLiteral("button.background"), QStringLiteral("component.background"));
    inherit(QStringLiteral("dropdown.background"), QStringLiteral("input.background"));
    inherit(QStringLiteral("dropdown.background"), QStringLiteral("component.background"));
    inherit(QStringLiteral("dropdown.border"), QStringLiteral("input.border"));
    inherit(QStringLiteral("dropdown.border"), QStringLiteral("component.border"));
    inherit(QStringLiteral("status.play"), QStringLiteral("status.success"));
    if (!declared(QStringLiteral("status.stop")))
        inherit(QStringLiteral("state.stop"), QStringLiteral("status.error"));
    inherit(QStringLiteral("dock.headerBackground"), QStringLiteral("shell.headerBackground"));
    inherit(QStringLiteral("qtAds.activeTabAccent"), QStringLiteral("state.activated"));
    inherit(QStringLiteral("qtPalette.accent"), QStringLiteral("state.activated"));
    inherit(QStringLiteral("log.category"), QStringLiteral("status.info"));
    inherit(QStringLiteral("log.category"), QStringLiteral("text.secondary"));
    inherit(QStringLiteral("tool.play"), QStringLiteral("status.success"));
    inherit(QStringLiteral("toolbar.background"), QStringLiteral("panel.background"));
    inherit(QStringLiteral("toolbar.control.background"), QStringLiteral("button.background"));
    inherit(QStringLiteral("toolbar.control.background"), QStringLiteral("input.background"));
    inherit(QStringLiteral("toolbar.control.background"), QStringLiteral("component.background"));
    inherit(QStringLiteral("toolbar.control.border"), QStringLiteral("button.border"));
    inherit(QStringLiteral("toolbar.overlineFirst"), QStringLiteral("interaction.highlightFirst"));
    inherit(QStringLiteral("toolbar.overlineSecond"), QStringLiteral("interaction.highlightSecond"));
    inherit(QStringLiteral("meter.spectrum.gradientLow"), QStringLiteral("interaction.highlightFirst"));
    inherit(QStringLiteral("meter.spectrum.gradientHigh"), QStringLiteral("interaction.highlightSecond"));
    for (const auto& [target, source] : chartFrameSources().asKeyValueRange())
        inherit(target, source);
    inherit(QStringLiteral("blueprint.canvasBackground"), QStringLiteral("container.canvasBackground"));
    inherit(QStringLiteral("nodeGraph.node.headerBackground"), QStringLiteral("header.secondary"));
    inherit(QStringLiteral("nodeGraph.node.bodyNormal"), QStringLiteral("container.fieldsBackground"));
    inherit(QStringLiteral("blueprint.nodeBorder"), QStringLiteral("border.container"));
    inherit(QStringLiteral("blueprint.nodeBorder"), QStringLiteral("border.layout"));
    if (!declared(QStringLiteral("nodeGraph.pin.audio")) && !declared(QStringLiteral("blueprint.nodePort")))
        inherit(QStringLiteral("blueprint.nodePortBackground"), QStringLiteral("state.activated"));
    inherit(QStringLiteral("blueprint.nodePortForeground"), QStringLiteral("state.activatedText"));
    inherit(QStringLiteral("blueprint.selected"), QStringLiteral("interaction.selected"));
    inherit(QStringLiteral("blueprint.nodeSelectedFirst"), QStringLiteral("interaction.highlightFirst"));
    inherit(QStringLiteral("blueprint.nodeSelectedSecond"), QStringLiteral("interaction.highlightSecond"));
    inherit(QStringLiteral("waveform.timeRulerBackground"), QStringLiteral("table.shellBackground"));
    inherit(QStringLiteral("timeline.rulerMajorBackground"), QStringLiteral("table.shellBackground"));
    inherit(QStringLiteral("timeline.rulerMinorBackground"), QStringLiteral("table.shellBackground"));
    if (!declared(QStringLiteral("track.background")))
        inherit(QStringLiteral("timeline.trackBackground"), QStringLiteral("container.canvasBackground"));
    inherit(QStringLiteral("timeline.trackHeaderBackground"), QStringLiteral("container.fieldsBackground"));
    inherit(QStringLiteral("timeline.trackHeaderBackground"), QStringLiteral("content.background"));
    inherit(QStringLiteral("waveform.grid"), QStringLiteral("border.tick"));
    inherit(QStringLiteral("waveform.rulerTick"), QStringLiteral("waveform.grid"));
    inherit(QStringLiteral("waveform.rulerTick"), QStringLiteral("border.tick"));
    inherit(QStringLiteral("timeline.grid"), QStringLiteral("border.tick"));
    inherit(QStringLiteral("curve.crosshair"), QStringLiteral("border.tick"));
    inherit(QStringLiteral("meter.interaction.crosshair"), QStringLiteral("curve.crosshair"));
    inherit(QStringLiteral("tool.stop"), QStringLiteral("state.stop"));
    inherit(QStringLiteral("tool.stop"), QStringLiteral("status.stop"));
    inherit(QStringLiteral("tool.stop"), QStringLiteral("status.error"));
    inherit(QStringLiteral("tool.capture"), QStringLiteral("status.error"));
    inherit(QStringLiteral("tool.reset"), QStringLiteral("status.warning"));
    inherit(QStringLiteral("tool.lockAudition"), QStringLiteral("state.activated"));
    inherit(QStringLiteral("tool.remote"), QStringLiteral("status.warning"));
    return sources;
}

bool collectRoleOverrides(SemanticDocuments& documents,
                          const DiscoveredPackage& package,
                          const QVector<ThemeColorRole>& roles,
                          const ThemeSnapshot& snapshot,
                          ThemeColorOverrides& overrides,
                          QList<ThemePackageDiagnostic>& diagnostics)
{
    struct BoundColor {
        const ThemeColorRole* role;
        bool scaledAlpha;
    };
    const QString prefix = package.displayRoot + QLatin1Char('/');
    QHash<const QColor*, BoundColor> bindings;
    for (const auto& role : roles)
    {
        for (const auto& binding : role.bindings)
            bindings.insert(themeColorSlot(binding.target, snapshot), {&role, binding.alpha || binding.lightAlpha});
        if (!role.key.startsWith(QStringLiteral("global.")) && !role.key.startsWith(QStringLiteral("local.")))
            continue;
        const auto direct = documents.tokens.colors.find(role.key);
        if (direct == documents.tokens.colors.end())
            continue;
        const QColor value(*direct);
        if (documents.colors || !value.isValid())
        {
            diagnostics.append(diagnostic(documents.colors ? ThemePackageErrorCode::InvalidValue : ThemePackageErrorCode::InvalidColor,
                prefix + package.manifest.entries.tokens, QStringLiteral("$.colors.") + role.key,
                documents.colors ? QStringLiteral("This role is already defined by this package's palettes.")
                                 : QStringLiteral("Invalid color value.")));
            return false;
        }
        overrides.insert(role.key, value);
        documents.tokens.colors.erase(direct);
    }
    for (auto [key, source] : documents.tokens.sources.asKeyValueRange())
    {
        const QString file = prefix + package.manifest.entries.tokens;
        const QString path = QStringLiteral("$.colors.") + key;
        if (!findThemeColorRole(roles, key) || !findThemeColorRole(roles, source))
        {
            diagnostics.append(diagnostic(ThemePackageErrorCode::UnknownSemanticKey, file, path,
                QStringLiteral("The color role and its source must both be declared.")));
            return false;
        }
        if (documents.colors)
        {
            diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidValue, file, path,
                QStringLiteral("This role is already defined by this package's palettes.")));
            return false;
        }
    }
    const auto collect = [&](const QMap<QString, QString>& colors, const QString& relative) {
        for (auto color = colors.constBegin(); color != colors.constEnd(); ++color)
        {
            const auto* target = themeColorSlot(color.key(), snapshot);
            if (!target || !bindings.contains(target))
                continue;
            const auto binding = bindings.value(target);
            const QString& roleKey = binding.role->key;
            QString conflict;
            if (documents.colors)
                conflict = QStringLiteral("Color role '%1' is defined by this package's palettes; remove the direct render color assignment.").arg(roleKey);
            else if (documents.tokens.sources.contains(roleKey))
                conflict = QStringLiteral("Color role '%1' already inherits a source in this package.").arg(roleKey);
            else if (binding.scaledAlpha)
                conflict = QStringLiteral("Color target '%1' has an alpha multiplier binding; override role '%2' in a color definition instead.")
                    .arg(color.key(), roleKey);
            const QColor value(color.value());
            if (conflict.isEmpty() && overrides.contains(roleKey) && overrides.value(roleKey) != value)
                conflict = QStringLiteral("Multiple render color assignments give conflicting values to role '%1'.").arg(roleKey);
            if (!conflict.isEmpty())
            {
                diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidValue,
                    prefix + relative, QStringLiteral("$.colors.") + color.key(), conflict));
                return false;
            }
            overrides.insert(roleKey, value);
        }
        return true;
    };
    if (!collect(documents.tokens.colors, package.manifest.entries.tokens)
        || !collect(documents.curve.colors, package.manifest.entries.visuals.curve)
        || !collect(documents.meter.colors, package.manifest.entries.visuals.meter)
        || !collect(documents.waveform.colors, package.manifest.entries.visuals.waveform))
        return false;
#define COLLECT_VISUAL(name) \
    if (!collect(documents.name.colors, package.manifest.entries.visuals.name.value_or(package.manifest.entries.tokens))) return false
    COLLECT_VISUAL(nodeGraph);
    COLLECT_VISUAL(blueprint);
    COLLECT_VISUAL(timeline);
    COLLECT_VISUAL(music);
    COLLECT_VISUAL(log);
    COLLECT_VISUAL(ai);
#undef COLLECT_VISUAL
    return true;
}

}

QString builtinThemeId()
{
    return QString::fromLatin1(kBuiltinThemeId);
}

const QList<std::pair<QString, QStringList>>& legacyStudioColorRoles()
{
    static const auto keys = renamedStudioColorTokens() + QList<std::pair<QString, QStringList>>{
        {QStringLiteral("local.meter.ruler.background"), {}},
        {QStringLiteral("meter.rulerBackground"), {}},
        {QStringLiteral("local.curve.ruler.background"), {}},
        {QStringLiteral("curve.rulerBackground"), {}},
        {QStringLiteral("local.meter.shell.background"), {}},
        {QStringLiteral("local.meter.canvas.background"), {}},
        {QStringLiteral("local.meter.peak.normal"), {QStringLiteral("local.meter.peak.gradient.normal")}},
        {QStringLiteral("local.meter.peak.warning"), {QStringLiteral("local.meter.peak.gradient.warning")}},
        {QStringLiteral("local.meter.peak.overload"), {QStringLiteral("local.meter.peak.gradient.overload")}},
        {QStringLiteral("local.meter.peak.gradient.upper"), {}},
        {QStringLiteral("local.meter.peak.upper"), {}},
        {QStringLiteral("local.meter.peak.rms.overlay"), {}},
        {QStringLiteral("meter.peakMeter.gradientYellow"), {}},
        {QStringLiteral("meter.peakMeter.rmsOverlay"), {}},
        {QStringLiteral("local.meter.peak.hold.line"), {QStringLiteral("local.meter.peak.holdline")}},
        {QStringLiteral("local.meter.spectrum.line"), {QStringLiteral("local.meter.spectrum.peak")}},
        {QStringLiteral("local.meter.spectrum.peak.line"), {QStringLiteral("local.meter.spectrum.holdline")}},
        {QStringLiteral("local.meter.spectrogram.gradient.floor"), {}},
        {QStringLiteral("local.meter.spectrogram.gradient.peak"), {QStringLiteral("local.meter.spectrogram.gradient.high")}},
        {QStringLiteral("meter.spectrogram.gradientPeak"), {}},
        {QStringLiteral("meter.spectrogram.emptyHistory"), {}},
        {QStringLiteral("meter.peakMeter.canvasBackground"), {}},
        {QStringLiteral("local.curve.attenuation.volume"), {QStringLiteral("local.curve.volume")}},
        {QStringLiteral("local.curve.attenuation.pitch"), {QStringLiteral("local.curve.pitch")}},
        {QStringLiteral("local.waveform.fade"), {QStringLiteral("local.curve.fade")}},
        {QStringLiteral("waveform.fadeHandle"), {QStringLiteral("local.curve.fade")}},
        {QStringLiteral("local.curve.grid.fade"), {QStringLiteral("local.curve.fade")}},
        {QStringLiteral("curve.gridFade"), {QStringLiteral("local.curve.fade")}},
        {QStringLiteral("local.curve.parameter.binding"), {}},
        {QStringLiteral("global.component.control.background"), {QStringLiteral("global.component.input.background"), QStringLiteral("global.component.dropdown.background")}},
        {QStringLiteral("global.component.control.border"), {QStringLiteral("global.component.input.border"), QStringLiteral("global.component.dropdown.border")}},
        {QStringLiteral("state.stop"), {QStringLiteral("global.state.stop")}},
        {QStringLiteral("tool.stop"), {QStringLiteral("global.state.stop")}},
        {QStringLiteral("status.stop"), {QStringLiteral("global.state.stop")}},
        {QStringLiteral("local.assistant.stop"), {}},
        {QStringLiteral("local.tools.play"), {QStringLiteral("local.toolbar.play")}},
        {QStringLiteral("local.tools.stop"), {QStringLiteral("local.toolbar.stop")}},
        {QStringLiteral("local.tools.reset"), {QStringLiteral("local.toolbar.reset")}},
        {QStringLiteral("local.tools.remote"), {QStringLiteral("local.toolbar.remote")}},
        {QStringLiteral("local.tools.capture"), {QStringLiteral("local.toolbar.capture")}},
        {QStringLiteral("local.waveform.static.quiet"), {QStringLiteral("local.waveform.level.quiet")}},
        {QStringLiteral("local.waveform.static.peak"), {QStringLiteral("local.waveform.level.peak")}},
        {QStringLiteral("local.waveform.ruler.background"), {}},
        {QStringLiteral("local.waveform.shell.background"), {}},
        {QStringLiteral("local.waveform.canvas.background"), {}},
        {QStringLiteral("local.waveform.border"), {}},
        {QStringLiteral("waveform.border"), {}},
        {QStringLiteral("local.waveform.grid"), {}},
        {QStringLiteral("waveform.grid"), {}},
        {QStringLiteral("waveform.dbScale.grid"), {}},
        {QStringLiteral("waveform.rulerBackground"), {}},
        {QStringLiteral("waveform.canvasBackground"), {}},
        {QStringLiteral("local.waveform.handle.trim"), {QStringLiteral("local.waveform.trim")}},
        {QStringLiteral("local.waveform.handle.loop"), {}},
        {QStringLiteral("local.waveform.multiband.low"), {}},
        {QStringLiteral("local.waveform.multiband.mid"), {}},
        {QStringLiteral("local.waveform.multiband.high"), {}},
        {QStringLiteral("local.blueprint.grid.dot"), {QStringLiteral("local.blueprint.grid")}},
        {QStringLiteral("local.blueprint.node.port"), {QStringLiteral("local.blueprint.node.port.background")}},
        {QStringLiteral("local.blueprint.port.audio"), {QStringLiteral("local.blueprint.node.port.background")}},
        {QStringLiteral("blueprint.nodePort"), {QStringLiteral("local.blueprint.node.port.background")}},
        {QStringLiteral("nodeGraph.pin.audio"), {QStringLiteral("local.blueprint.node.port.background")}},
        {QStringLiteral("local.blueprint.port.control"), {}},
        {QStringLiteral("local.blueprint.port.value"), {}},
        {QStringLiteral("local.blueprint.connection.containment"), {QStringLiteral("local.blueprint.connection")}},
        {QStringLiteral("blueprint.containment"), {QStringLiteral("local.blueprint.connection")}},
        {QStringLiteral("local.blueprint.connection.placement"), {}},
        {QStringLiteral("local.blueprint.connection.organization"), {}},
        {QStringLiteral("nodeGraph.node.shadow"), {QStringLiteral("local.blueprint.shadow")}},
        {QStringLiteral("local.blueprint.node.waveform"), {}},
        {QStringLiteral("nodeGraph.node.blueprintWaveform"), {}},
        {QStringLiteral("nodeGraph.node.waveformBg"), {}},
        {QStringLiteral("waveform.rawPeaks.background"), {}},
        {QStringLiteral("local.timeline.ruler.background"), {}},
        {QStringLiteral("local.timeline.shell.background"), {}},
        {QStringLiteral("local.timeline.border"), {}},
        {QStringLiteral("timeline.border"), {}},
        {QStringLiteral("local.timeline.grid"), {}},
        {QStringLiteral("timeline.grid"), {}},
        {QStringLiteral("timeline.rulerBackground"), {}},
        {QStringLiteral("local.timeline.track.background"), {QStringLiteral("local.timeline.track.background.body")}},
        {QStringLiteral("local.timeline.track.background.alternate"), {}},
        {QStringLiteral("local.tools.toolbar.background"), {QStringLiteral("local.toolbar.background")}},
        {QStringLiteral("local.timeline.clip.selected"), {}}, {QStringLiteral("local.timeline.clip.text"), {}},
        {QStringLiteral("local.timeline.marker.transition"), {}},
        {QStringLiteral("local.startup.wave.shadow"), {}}, {QStringLiteral("local.startup.wave.low"), {}},
        {QStringLiteral("local.startup.wave.high"), {}}, {QStringLiteral("local.startup.wave.highlight"), {}}
    };
    return keys;
}

bool applyThemeColor(ThemeSnapshot& theme, const QString& key, const QColor& color)
{
    auto* target = themeColorSlot(key, theme);
    if (!target || !color.isValid())
        return false;
    *target = color;
    return true;
}

QColor readThemeColor(const ThemeSnapshot& theme, const QString& key)
{
    const auto* color = themeColorSlot(key, theme);
    return color ? *color : QColor{};
}

ThemePackageDiscoveryResult discoverThemePackages(
    const QString& themesRoot,
    const ThemePackageLoadOptions& options)
{
    ThemePackageDiscoveryResult result;
    for (const auto& theme : kBuiltinThemes)
        result.themes.append(ThemePackageDescriptor{
            QString::fromLatin1(theme.id), QString::fromLatin1(theme.displayName),
            options.harkenVersion, true});

    const QFileInfo rootInfo(themesRoot);
    const QString rootCanonical = rootInfo.canonicalFilePath();
    if (!rootInfo.exists())
        return result;
    if (!rootInfo.isDir() || rootCanonical.isEmpty())
    {
        result.diagnostics.append(diagnostic(
            ThemePackageErrorCode::FileNotFound, themesRoot,
            QStringLiteral("$"), QStringLiteral("Theme root is not a directory.")));
        return result;
    }

    const QFileInfoList directories = QDir(rootCanonical).entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
    int packageCount = 0;
    for (const QFileInfo& directory : directories)
    {
        if (QFileInfo::exists(QDir(directory.absoluteFilePath()).filePath(
                QStringLiteral("manifest.json"))))
            ++packageCount;
    }
    if (packageCount > options.limits.maximumThemeCount)
    {
        result.diagnostics.append(diagnostic(
            ThemePackageErrorCode::ResourceLimit, themesRoot,
            QStringLiteral("$"), QStringLiteral("Theme count exceeds the limit.")));
        return result;
    }

    qsizetype totalBytes = 0;
    QMap<QString, ThemePackageDescriptor> discovered;
    QSet<QString> duplicateIds;
    for (const QFileInfo& directory : directories)
    {
        const QString packageRoot = directory.canonicalFilePath();
        if (packageRoot.isEmpty() || !isContained(rootCanonical, packageRoot))
        {
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::PathEscape, directory.fileName(),
                QStringLiteral("$"),
                QStringLiteral("Theme directory resolves outside the theme root.")));
            continue;
        }
        const QString displayPath = directory.fileName()
            + QStringLiteral("/manifest.json");
        const QString manifestPath = QDir(packageRoot).filePath(
            QStringLiteral("manifest.json"));
        if (!QFileInfo::exists(manifestPath))
            continue;
        const auto constrainedManifest = constrainedPath(
            packageRoot, QStringLiteral("manifest.json"), true, displayPath,
            QStringLiteral("$"), result.diagnostics);
        if (!constrainedManifest)
            continue;
        const auto bytes = readJsonFile(*constrainedManifest, displayPath,
                                        options.limits, totalBytes,
                                        result.diagnostics);
        if (!bytes)
            continue;
        const auto parsed = parseThemeManifest(*bytes, displayPath);
        if (!parsed.ok())
        {
            result.diagnostics.append(parsed.diagnostics);
            continue;
        }
        if (!isStableId(parsed.value->id) || !parseVersion(parsed.value->version))
        {
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::InvalidValue, displayPath,
                QStringLiteral("$.id"),
                QStringLiteral("Theme IDs and versions must use stable formats.")));
            continue;
        }
        if (findBuiltinTheme(parsed.value->id)
            || duplicateIds.contains(parsed.value->id)
            || discovered.contains(parsed.value->id))
        {
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::DuplicateThemeId, displayPath,
                QStringLiteral("$.id"),
                QStringLiteral("Theme ID is duplicated or reserved.")));
            discovered.remove(parsed.value->id);
            duplicateIds.insert(parsed.value->id);
            continue;
        }
        discovered.insert(parsed.value->id, ThemePackageDescriptor{
            parsed.value->id, parsed.value->displayName,
            parsed.value->version, false});
    }

    for (const ThemePackageDescriptor& descriptor : discovered)
        result.themes.append(descriptor);
    return result;
}

ThemePackageLoadResult loadThemePackageCandidate(
    const QString& themesRoot,
    const QString& themeId,
    const ThemePackageLoadOptions& options)
{
    ThemePackageLoadResult result;
    if (const auto* builtin = findBuiltinTheme(themeId))
    {
        ThemePackageCandidate candidate;
        candidate.manifest.id = themeId;
        candidate.manifest.displayName = QString::fromLatin1(builtin->displayName);
        candidate.manifest.version = options.harkenVersion;
        candidate.manifest.schemaVersion = ThemePackageContract::maximumSchemaVersion;
        candidate.colorRoles = studioDefaultColorRoles();
        candidate.colorPreview = studioDefaultColorPreview();
        candidate.palettes = createStudioDefaultPalettes();
        candidate.defaultPaletteId = QStringLiteral("dark");
        candidate.snapshot = candidate.palettes.front().snapshot;
        candidate.inheritanceOrder.append(themeId);
        result.candidate = std::move(candidate);
        return result;
    }

    const QFileInfo rootInfo(themesRoot);
    const QString rootCanonical = rootInfo.canonicalFilePath();
    if (!rootInfo.isDir() || rootCanonical.isEmpty())
    {
        result.diagnostics.append(diagnostic(
            ThemePackageErrorCode::FileNotFound, themesRoot,
            QStringLiteral("$"), QStringLiteral("Theme root does not exist.")));
        return result;
    }

    QDir root(rootCanonical);
    const QFileInfoList directories = root.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
    int packageCount = 0;
    for (const QFileInfo& directory : directories)
    {
        if (QFileInfo::exists(QDir(directory.absoluteFilePath()).filePath(
                QStringLiteral("manifest.json"))))
            ++packageCount;
    }
    if (packageCount > options.limits.maximumThemeCount)
    {
        result.diagnostics.append(diagnostic(
            ThemePackageErrorCode::ResourceLimit, themesRoot,
            QStringLiteral("$"), QStringLiteral("Theme count exceeds the limit.")));
        return result;
    }

    QMap<QString, DiscoveredPackage> packages;
    QSet<QString> duplicateIds;
    QList<ThemePackageDiagnostic> firstSkippedDiagnostics;
    const auto rememberSkipped = [&firstSkippedDiagnostics](
                                     const QList<ThemePackageDiagnostic>& diagnostics) {
        if (firstSkippedDiagnostics.isEmpty() && !diagnostics.isEmpty())
            firstSkippedDiagnostics = diagnostics;
    };
    for (const QFileInfo& directory : directories)
    {
        QList<ThemePackageDiagnostic> packageDiagnostics;
        qsizetype packageManifestBytes = 0;
        const QString packageRoot = directory.canonicalFilePath();
        if (packageRoot.isEmpty() || !isContained(rootCanonical, packageRoot))
            continue;
        const QString displayPath = directory.fileName()
            + QStringLiteral("/manifest.json");
        const QString manifestPath = QDir(packageRoot).filePath(
            QStringLiteral("manifest.json"));
        if (!QFileInfo::exists(manifestPath))
            continue;
        const auto constrainedManifest = constrainedPath(
            packageRoot, QStringLiteral("manifest.json"), true, displayPath,
            QStringLiteral("$"), packageDiagnostics);
        if (!constrainedManifest)
        {
            rememberSkipped(packageDiagnostics);
            continue;
        }
        const auto bytes = readJsonFile(*constrainedManifest, displayPath,
                                        options.limits,
                                        packageManifestBytes,
                                        packageDiagnostics);
        if (!bytes)
        {
            rememberSkipped(packageDiagnostics);
            continue;
        }
        const auto parsed = parseThemeManifest(*bytes, displayPath);
        if (!parsed.ok())
        {
            rememberSkipped(parsed.diagnostics);
            continue;
        }
        if (!isStableId(parsed.value->id)
            || (parsed.value->baseThemeId
                && !isStableId(*parsed.value->baseThemeId))
            || !parseVersion(parsed.value->version))
        {
            rememberSkipped({diagnostic(
                ThemePackageErrorCode::InvalidValue, displayPath,
                QStringLiteral("$.id"),
                QStringLiteral("Theme IDs and versions must use stable formats."))});
            continue;
        }
        if (findBuiltinTheme(parsed.value->id)
            || duplicateIds.contains(parsed.value->id)
            || packages.contains(parsed.value->id))
        {
            packages.remove(parsed.value->id);
            duplicateIds.insert(parsed.value->id);
            continue;
        }
        packages.insert(parsed.value->id,
                        DiscoveredPackage{packageRoot, directory.fileName(),
                                          *parsed.value, packageManifestBytes});
    }

    if (!packages.contains(themeId))
    {
        const bool duplicate = duplicateIds.contains(themeId);
        if (!duplicate && packages.isEmpty() && !firstSkippedDiagnostics.isEmpty())
        {
            result.diagnostics = firstSkippedDiagnostics;
            return result;
        }
        result.diagnostics.append(diagnostic(
            duplicate ? ThemePackageErrorCode::DuplicateThemeId
                      : ThemePackageErrorCode::FileNotFound,
            themesRoot, QStringLiteral("$.id"),
            duplicate ? QStringLiteral("Requested theme ID is duplicated.")
                      : QStringLiteral("Requested theme was not found.")));
        return result;
    }

    QList<const DiscoveredPackage*> chain;
    QSet<QString> visiting;
    QString currentId = themeId;
    while (!findBuiltinTheme(currentId))
    {
        if (visiting.contains(currentId))
        {
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::InheritanceCycle,
                packages.value(currentId).displayRoot
                    + QStringLiteral("/manifest.json"),
                QStringLiteral("$.baseThemeId"),
                QStringLiteral("Theme inheritance contains a cycle.")));
            return result;
        }
        if (chain.size() >= options.limits.maximumInheritanceDepth)
        {
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::InheritanceDepthExceeded,
                packages.value(currentId).displayRoot
                    + QStringLiteral("/manifest.json"),
                QStringLiteral("$.baseThemeId"),
                QStringLiteral("Theme inheritance depth exceeds the limit.")));
            return result;
        }
        const auto packageIt = packages.constFind(currentId);
        if (packageIt == packages.constEnd())
        {
            const DiscoveredPackage* child = chain.isEmpty() ? nullptr : chain.back();
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::MissingBaseTheme,
                child ? child->displayRoot + QStringLiteral("/manifest.json")
                      : themesRoot,
                QStringLiteral("$.baseThemeId"),
                QStringLiteral("Base theme was not found.")));
            return result;
        }
        visiting.insert(currentId);
        chain.append(&packageIt.value());
        currentId = packageIt->manifest.baseThemeId.value_or(
            QString::fromLatin1(kBuiltinThemeId));
    }
    std::reverse(chain.begin(), chain.end());

    qsizetype totalBytes = 0;
    for (const DiscoveredPackage* package : chain)
    {
        if (totalBytes > options.limits.maximumTotalBytes - package->manifestBytes)
        {
            result.diagnostics.append(diagnostic(
                ThemePackageErrorCode::ResourceLimit,
                package->displayRoot + QStringLiteral("/manifest.json"),
                QStringLiteral("$"),
                QStringLiteral("Theme JSON read budget exceeded.")));
            return result;
        }
        totalBytes += package->manifestBytes;
    }
    SemanticDocuments merged;
    ThemePackageCandidate candidate;
    QVector<ThemeColorRole> colorRoles = studioDefaultColorRoles();
    QVector<ThemeColorPreviewItem> colorPreview = studioDefaultColorPreview();
    QList<ColorPalette> palettes = createStudioDefaultPalettes();
    QString defaultPaletteId = QStringLiteral("dark");
    ThemeSnapshot snapshot = *palettes.front().snapshot;
    for (const DiscoveredPackage* package : chain)
    {
        if (!compatible(*package, options, result.diagnostics))
            return result;
        auto documents = loadDocuments(*package, options, totalBytes, candidate.usesStudioDefaultColorRoles,
                                             result.diagnostics);
        if (!documents)
            return result;
        if (documents->colors)
        {
            candidate.usesStudioDefaultColorRoles = false;
            colorRoles = documents->colors->roles;
            colorPreview = documents->colors->preview.value_or(QVector<ThemeColorPreviewItem>{});
            if (!validateColorBindings(colorRoles, snapshot,
                    package->displayRoot + QLatin1Char('/') + *package->manifest.entries.colors,
                    result.diagnostics))
                return result;
        }
        if (candidate.usesStudioDefaultColorRoles && package->manifest.schemaVersion == 7)
            migrateV7StudioBorders(documents->tokens.colors, documents->tokens.sources);
        if (candidate.usesStudioDefaultColorRoles)
        {
            for (const auto& [oldKey, keys] : legacyStudioColorRoles())
            {
                auto& tokens = documents->tokens;
                const auto color = tokens.colors.take(oldKey);
                const auto source = tokens.sources.take(oldKey);
                for (const auto& key : keys)
                {
                    if (tokens.colors.contains(key) || tokens.sources.contains(key)) continue;
                    if (!color.isEmpty()) tokens.colors.insert(key, color);
                    else if (!source.isEmpty()) tokens.sources.insert(key, source);
                }
                if (oldKey.startsWith(QStringLiteral("global.")) && !keys.isEmpty())
                    for (auto& target : tokens.sources)
                        if (target == oldKey)
                            target = keys.first();
            }
        }
        SemanticDocuments effective = merged;
        overlay(effective, *documents);
        ThemeColorOverrides roleOverrides;
        if (!collectRoleOverrides(*documents, *package, colorRoles, snapshot,
                                  roleOverrides, result.diagnostics))
            return result;
        if (candidate.usesStudioDefaultColorRoles)
        {
            const auto copyLegacy = [&](const QString& oldTarget, const QString& target, const QString& role) {
                const auto value = documents->tokens.colors.constFind(oldTarget);
                if (value != documents->tokens.colors.cend() && !effective.tokens.colors.contains(target)
                    && !effective.tokens.colors.contains(role) && !roleOverrides.contains(role))
                    roleOverrides.insert(role, QColor(*value));
            };
            copyLegacy(QStringLiteral("status.info"), QStringLiteral("state.marked"), QStringLiteral("global.state.marked"));
            copyLegacy(QStringLiteral("content.background"), QStringLiteral("container.fieldsBackground"), QStringLiteral("global.background.container.fields"));
            copyLegacy(QStringLiteral("border.layout"), QStringLiteral("border.container"), QStringLiteral("global.background.border.zone"));
            copyLegacy(QStringLiteral("component.background"), QStringLiteral("input.background"), QStringLiteral("global.component.input.background"));
            copyLegacy(QStringLiteral("component.border"), QStringLiteral("input.border"), QStringLiteral("global.component.input.border"));
            copyLegacy(QStringLiteral("component.border"), QStringLiteral("table.border"), QStringLiteral("global.component.table.border"));
            copyLegacy(QStringLiteral("component.background"), QStringLiteral("button.background"), QStringLiteral("global.component.button.background"));
            copyLegacy(QStringLiteral("component.background"), QStringLiteral("dropdown.background"), QStringLiteral("global.component.dropdown.background"));
            copyLegacy(QStringLiteral("component.border"), QStringLiteral("dropdown.border"), QStringLiteral("global.component.dropdown.border"));
            for (const auto& key : {QStringLiteral("component.background"), QStringLiteral("component.border"),
                                    QStringLiteral("status.info")})
            {
                documents->tokens.colors.remove(key);
                documents->tokens.sources.remove(key);
            }
        }
        const auto sources = inheritedColorSources(effective, colorRoles);
        if (documents->colors)
        {
            if (!applySemantics(*documents, *package, effective.assets, snapshot,
                                result.diagnostics))
                return result;
            palettes.clear();
            defaultPaletteId = documents->colors->defaultPalette;
            for (const auto& definition : documents->colors->palettes)
            {
                ThemeSnapshot paletteSnapshot = snapshot;
                paletteSnapshot.inheritedColorSources = sources;
                paletteSnapshot.colorScheme = definition.colorScheme;
                if (!resolveThemeColors(paletteSnapshot, colorRoles, definition.colors))
                {
                    result.diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidColor,
                        package->displayRoot + QLatin1Char('/') + *package->manifest.entries.colors,
                        QStringLiteral("$.palettes"), QStringLiteral("Palette colors could not be resolved.")));
                    return result;
                }
                palettes.append({definition.id, definition.displayName, definition.colors,
                    std::make_shared<const ThemeSnapshot>(std::move(paletteSnapshot)), definition.sources});
            }
        }
        else
        {
            for (auto& palette : palettes)
            {
                ThemeSnapshot paletteSnapshot = *palette.snapshot;
                paletteSnapshot.inheritedColorSources = sources;
                if (!applySemantics(*documents, *package, effective.assets,
                                    paletteSnapshot, result.diagnostics))
                    return result;
                overlayMap(palette.colors, roleOverrides);
                for (auto it = roleOverrides.cbegin(); it != roleOverrides.cend(); ++it)
                    palette.sources.remove(it.key());
                overlayMap(palette.sources, documents->tokens.sources);
                normalizeOpaqueThemeColors(colorRoles, palette.colors, palette.snapshot->ui.colors.workspaceBackground);
                auto resolved = resolvePaletteRoleColors(colorRoles, palette, {}, {});
                if (!resolved || !resolveThemeColors(paletteSnapshot, colorRoles, *resolved))
                {
                    result.diagnostics.append(diagnostic(ThemePackageErrorCode::InvalidColor,
                        package->displayRoot + QStringLiteral("/manifest.json"),
                        QStringLiteral("$.entries"), QStringLiteral("Inherited palette colors could not be resolved.")));
                    return result;
                }
                palette.colors = std::move(*resolved);
                palette.snapshot = std::make_shared<const ThemeSnapshot>(std::move(paletteSnapshot));
            }
        }
        const auto selected = std::find_if(palettes.cbegin(), palettes.cend(),
            [&defaultPaletteId](const ColorPalette& palette) { return palette.id == defaultPaletteId; });
        snapshot = *selected->snapshot;
        merged = std::move(effective);
    }

    if (packages.value(themeId).manifest.previewAssetId
        && !merged.assets.assets.contains(
            *packages.value(themeId).manifest.previewAssetId))
    {
        result.diagnostics.append(diagnostic(
            ThemePackageErrorCode::InvalidValue,
            packages.value(themeId).displayRoot
                + QStringLiteral("/manifest.json"),
            QStringLiteral("$.previewAsset"),
            QStringLiteral("Preview asset ID is not present in the merged asset map.")));
        return result;
    }
    candidate.manifest = packages.value(themeId).manifest;
    candidate.snapshot = std::make_shared<const ThemeSnapshot>(std::move(snapshot));
    QSet<QString> sourceRoles;
    for (const auto& role : std::as_const(colorRoles))
        if (!role.bindings.isEmpty())
            for (const auto& palette : std::as_const(palettes))
                if (palette.sources.contains(role.key))
                    sourceRoles.insert(palette.sources.value(role.key));
    colorRoles.removeIf([&](const ThemeColorRole& role) {
        if (!role.bindings.isEmpty() || sourceRoles.contains(role.key)) return false;
        candidate.retiredColorRoles.insert(role.key);
        for (auto& palette : palettes) {
            palette.colors.remove(role.key);
            palette.sources.remove(role.key);
        }
        return true;
    });
    candidate.colorRoles = std::move(colorRoles);
    candidate.colorPreview = std::move(colorPreview);
    candidate.palettes = std::move(palettes);
    candidate.defaultPaletteId = defaultPaletteId;
    candidate.assets = std::move(merged.assets);
    for (const DiscoveredPackage* package : chain)
        candidate.assetRoots.insert(package->manifest.id, package->root);
    candidate.inheritanceOrder.append(currentId);
    for (const DiscoveredPackage* package : chain)
        candidate.inheritanceOrder.append(package->manifest.id);
    result.candidate = std::move(candidate);
    return result;
}

}
