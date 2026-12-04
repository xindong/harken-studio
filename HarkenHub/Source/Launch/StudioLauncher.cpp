#include "Launch/StudioLauncher.h"

#include "Platform/PlatformPaths.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>

namespace harken::hub {

namespace {

QString hubText(const char* source)
{
    return QCoreApplication::translate("HarkenHub", source);
}

bool startStudioDetached(const QString& program,
                         const QStringList& arguments,
                         const QString& workingDirectory)
{
    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    if (!workingDirectory.isEmpty())
        process.setWorkingDirectory(workingDirectory);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* createArgs) {
            createArgs->inheritHandles = false;
        });
#endif
    return process.startDetached();
}

}

QStringList StudioLauncher::argumentsFor(const StudioLaunchSpec& spec)
{
    return {QStringLiteral("--project"), spec.projectPath};
}

QStringList StudioLauncher::argumentsForCreate(const StudioCreateSpec& spec)
{
    QStringList arguments = {
        QStringLiteral("--create-project"),
        QStringLiteral("--project-name"), spec.projectName,
        QStringLiteral("--project-location"), spec.projectLocation,
    };
    if (!spec.templateId.isEmpty()) {
        arguments << QStringLiteral("--project-template-id") << spec.templateId;
    }
    return arguments;
}

bool StudioLauncher::start(const StudioLaunchSpec& spec, QString* error)
{
    const QString program = spec.executablePath.isEmpty()
                                ? spec.installPath + QStringLiteral("/") +
                                      studioBinaryRelativePath()
                                : spec.executablePath;
    if (!QFileInfo::exists(program)) {
        *error = hubText("HarkenStudio executable is missing: %1")
                     .arg(program);
        return false;
    }
    if (!startStudioDetached(program, argumentsFor(spec),
                             spec.installPath)) {
        *error = hubText("HarkenStudio did not start");
        return false;
    }
    return true;
}

bool StudioLauncher::startCreate(const StudioCreateSpec& spec, QString* error)
{
    const QString program = spec.launch.executablePath.isEmpty()
                                ? spec.launch.installPath + QStringLiteral("/") +
                                      studioBinaryRelativePath()
                                : spec.launch.executablePath;
    if (!QFileInfo::exists(program)) {
        *error = hubText("HarkenStudio executable is missing: %1")
                     .arg(program);
        return false;
    }
    if (!startStudioDetached(program, argumentsForCreate(spec),
                             spec.launch.installPath)) {
        *error = hubText("HarkenStudio did not start");
        return false;
    }
    return true;
}

}
