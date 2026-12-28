#include "toolchain.hpp"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QVariantList>

#ifdef Q_OS_WIN
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace nl {
void configure_child(QProcess& process) {
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* args) { args->flags |= CREATE_NO_WINDOW; });
#else
    process.setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
}

namespace {
struct Output {
    bool ok{};
    QString text;
};

Output run(const QString& program, const QStringList& arguments, const QProcessEnvironment& env, int timeout_ms = 15000) {
    QProcess process;
    configure_child(process);
    process.setProcessEnvironment(env);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(5000)) return {};
    if (!process.waitForFinished(timeout_ms)) {
        process.kill();
        process.waitForFinished(2000);
        return {};
    }
    return {process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            QString::fromLocal8Bit(process.readAll())};
}

QString first_line(const QString& text) {
    for (const auto& line : text.split(QLatin1Char('\n')))
        if (!line.trimmed().isEmpty()) return line.trimmed();
    return {};
}

QString find(const QString& name, const QProcessEnvironment& env) {
    const QStringList dirs = env.value(QStringLiteral("PATH")).split(QDir::listSeparator(), Qt::SkipEmptyParts);
    return QStandardPaths::findExecutable(name, dirs);
}

#ifdef Q_OS_WIN
// Environment after VsDevCmd.bat, or empty when no Visual Studio C++ install is found.
QProcessEnvironment developer_environment(QString* source) {
    const auto system = QProcessEnvironment::systemEnvironment();
    const QString vswhere = QDir(system.value(QStringLiteral("ProgramFiles(x86)"))).filePath(
        QStringLiteral("Microsoft Visual Studio/Installer/vswhere.exe"));
    if (!QFileInfo::exists(vswhere)) return {};
    const auto where = run(vswhere, {QStringLiteral("-latest"), QStringLiteral("-products"), QStringLiteral("*"),
                                     QStringLiteral("-requires"), QStringLiteral("Microsoft.VisualStudio.Component.VC.Tools.x86.x64"),
                                     QStringLiteral("-property"), QStringLiteral("installationPath"), QStringLiteral("-utf8")},
                           system);
    const QString install = first_line(where.text);
    const QString script = QDir(install).filePath(QStringLiteral("Common7/Tools/VsDevCmd.bat"));
    if (!where.ok || install.isEmpty() || !QFileInfo::exists(script)) return {};
    const QString arch = QSysInfo::currentCpuArchitecture() == QLatin1String("arm64") ? QStringLiteral("arm64")
                                                                                       : QStringLiteral("amd64");
    QProcess process;
    configure_child(process);
    process.setProcessEnvironment(system);
    process.setProgram(system.value(QStringLiteral("ComSpec"), QStringLiteral("cmd.exe")));
    process.setNativeArguments(QStringLiteral("/d /s /c \"\"%1\" -no_logo -arch=%2 -host_arch=%2 >nul 2>&1 && set\"")
                                   .arg(QDir::toNativeSeparators(script), arch));
    process.start();
    if (!process.waitForFinished(60000) || process.exitCode() != 0) return {};
    QProcessEnvironment env;
    for (const auto& line : QString::fromLocal8Bit(process.readAllStandardOutput()).split(QStringLiteral("\r\n"))) {
        const auto split = line.indexOf(QLatin1Char('='));
        if (split > 0) env.insert(line.left(split), line.mid(split + 1));
    }
    if (env.isEmpty()) return {};
    // VsDevCmd does not put Visual Studio's own Clang ("C++ Clang tools") on PATH;
    // add it as Visual Studio's CMake integration does.
    const QString llvm = QDir(env.value(QStringLiteral("VCINSTALLDIR"))).filePath(
        arch == QLatin1String("arm64") ? QStringLiteral("Tools/Llvm/ARM64/bin") : QStringLiteral("Tools/Llvm/x64/bin"));
    if (QFileInfo::exists(QDir(llvm).filePath(QStringLiteral("clang-cl.exe"))))
        env.insert(QStringLiteral("PATH"), QDir::toNativeSeparators(llvm) + QLatin1Char(';') + env.value(QStringLiteral("PATH")));
    *source = QDir::toNativeSeparators(script);
    return env;
}
#endif
} // namespace

bool Toolchain::buildReady() const {
    if (!pythonReady()) return false;
    for (const auto& tool : tools)
        if (!tool.found) return false;
    return true;
}

QVariantMap Toolchain::toMap() const {
    QVariantList list;
    list.push_back(QVariantMap{{QStringLiteral("name"), QStringLiteral("Python")},
                               {QStringLiteral("found"), pythonReady()},
                               {QStringLiteral("path"), python.join(QLatin1Char(' '))},
                               {QStringLiteral("version"), pythonVersion}});
    for (const auto& tool : tools)
        list.push_back(QVariantMap{{QStringLiteral("name"), tool.name}, {QStringLiteral("found"), tool.found},
                                   {QStringLiteral("path"), QDir::toNativeSeparators(tool.path)},
                                   {QStringLiteral("version"), tool.version}});
    return {{QStringLiteral("checked"), checked},
            {QStringLiteral("pythonReady"), pythonReady()},
            {QStringLiteral("autoSetup"), autoSetup},
            {QStringLiteral("buildReady"), buildReady()},
            {QStringLiteral("environment"), environmentSource},
            {QStringLiteral("problem"), problem},
            {QStringLiteral("tools"), list}};
}

Toolchain detect_toolchain(const QString& python_override, const QString& dev_environment, const QStringList& build_tools,
                           const QString& root) {
    Toolchain result;
    result.checked = true;
    result.environment = QProcessEnvironment::systemEnvironment();
    result.environmentSource = QStringLiteral("inherited");
#ifdef Q_OS_WIN
    bool missing = false;
    for (const auto& tool : build_tools) missing = missing || find(tool, result.environment).isEmpty();
    // clang-cl also needs the Windows SDK and C++ library paths of a developer shell.
    missing = missing || !result.environment.contains(QStringLiteral("INCLUDE"));
    if (missing && dev_environment != QLatin1String("inherit")) {
        QString source;
        auto env = developer_environment(&source);
        if (!env.isEmpty()) {
            result.environment = env;
            result.environmentSource = source;
        }
    }
#else
    Q_UNUSED(dev_environment)
#endif
    // A release package carries pinned CMake and Ninja (and Python on Windows); they come first.
    // An LLVM installed in its default Windows location is a fallback compiler.
    QStringList path = result.environment.value(QStringLiteral("PATH")).split(QDir::listSeparator(), Qt::SkipEmptyParts);
    for (const auto& relative : {QStringLiteral("tools"), QStringLiteral("tools/cmake/bin")}) {
        const QString dir = QDir(root).filePath(relative);
        if (QFileInfo(dir).isDir()) path.prepend(QDir::toNativeSeparators(dir));
    }
#ifdef Q_OS_WIN
    const QString llvm = QDir(result.environment.value(QStringLiteral("ProgramFiles"))).filePath(QStringLiteral("LLVM/bin"));
    if (QFileInfo::exists(QDir(llvm).filePath(QStringLiteral("clang-cl.exe")))) path.append(QDir::toNativeSeparators(llvm));
    // Visual Studio may install its CMake and Ninja component in another instance than the
    // selected compiler; scripts/client.py looks there too, so the check matches what it runs.
    const QString vswhere = QDir(result.environment.value(QStringLiteral("ProgramFiles(x86)"))).filePath(
        QStringLiteral("Microsoft Visual Studio/Installer/vswhere.exe"));
    for (const auto& tool : {QStringLiteral("cmake"), QStringLiteral("ninja")}) {
        if (!build_tools.contains(tool) || !QFileInfo::exists(vswhere) ||
            !QStandardPaths::findExecutable(tool, path).isEmpty())
            continue;
        const auto found = run(vswhere, {QStringLiteral("-products"), QStringLiteral("*"), QStringLiteral("-utf8"),
                                         QStringLiteral("-find"),
                                         QStringLiteral("Common7/IDE/CommonExtensions/Microsoft/CMake/**/%1.exe").arg(tool)},
                               result.environment);
        const QString exe = first_line(found.text);
        if (found.ok && QFileInfo(exe).isFile()) path.append(QDir::toNativeSeparators(QFileInfo(exe).absolutePath()));
    }
#endif
    result.environment.insert(QStringLiteral("PATH"), path.join(QDir::listSeparator()));
    // Python: an explicit choice, else the usual launchers. The version check also
    // rejects the Windows Store alias, which exists on PATH but is not Python.
    QList<QStringList> candidates;
    const QString bundled = QDir(root).filePath(QStringLiteral("tools/python/python.exe"));
    if (!python_override.isEmpty()) candidates.push_back({python_override});
    else if (QFileInfo::exists(bundled)) candidates.push_back({bundled});
    else {
#ifdef Q_OS_WIN
        candidates = {{QStringLiteral("py"), QStringLiteral("-3")}, {QStringLiteral("python")}, {QStringLiteral("python3")}};
#else
        candidates = {{QStringLiteral("python3")}, {QStringLiteral("python")}};
#endif
    }
    static const QRegularExpression version(QStringLiteral(R"(Python (\d+)\.(\d+)(\.\d+)?)"));
    for (const auto& candidate : candidates) {
        const QString program = QFileInfo(candidate.first()).isAbsolute() ? candidate.first()
                                                                          : find(candidate.first(), result.environment);
        if (program.isEmpty()) continue;
        const auto out = run(program, candidate.mid(1) + QStringList{QStringLiteral("--version")}, result.environment);
        const auto match = version.match(out.text);
        if (!out.ok || !match.hasMatch()) continue;
        if (match.captured(1).toInt() < 3 || (match.captured(1).toInt() == 3 && match.captured(2).toInt() < 10)) {
            result.problem = QStringLiteral("Python 3.10 or newer is required");
            continue;
        }
        result.python = QStringList{program} + candidate.mid(1);
        result.pythonVersion = match.captured(0);
        result.problem.clear();
        break;
    }
    if (result.python.isEmpty() && result.problem.isEmpty()) result.problem = QStringLiteral("Python 3.10+ was not found");

    for (const auto& name : build_tools) {
        ToolReport report;
        report.name = name;
        report.path = find(name, result.environment);
        report.found = !report.path.isEmpty();
        if (report.found) report.version = first_line(run(report.path, {QStringLiteral("--version")}, result.environment).text);
        else if (result.problem.isEmpty())
            result.problem = QStringLiteral("C++ build tools are missing: see Settings > Preparation tools and Requirements in the README");
        result.tools.push_back(report);
    }
#ifdef Q_OS_WIN
    result.autoSetup = result.pythonReady() && QFileInfo::exists(bundled) &&
                       QFileInfo::exists(QDir(root).filePath(QStringLiteral("scripts/prepare_windows.py")));
#endif
    return result;
}
} // namespace nl
