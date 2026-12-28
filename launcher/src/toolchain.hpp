#pragma once
// Finds the tools preparation needs: Python for the project's CLI, and CMake,
// Ninja and Clang for offline native compilation. On Windows, when they are not
// on PATH, the environment of the newest Visual Studio developer shell is used
// (VsDevCmd.bat, located with vswhere). Nothing is installed.
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

namespace nl {
struct ToolReport {
    QString name;
    QString path;
    QString version;
    bool found{};
};

struct Toolchain {
    bool checked{};
    bool autoSetup{}; // Packaged setup can provision missing Windows tools on first preparation.
    QStringList python; // program followed by leading arguments, e.g. {"py", "-3"}
    QString pythonVersion;
    QProcessEnvironment environment;
    QString environmentSource; // "inherited" or the VsDevCmd.bat used
    QVector<ToolReport> tools;
    QString problem; // first missing requirement (English; translated by the UI)

    [[nodiscard]] bool pythonReady() const { return !python.isEmpty(); }
    [[nodiscard]] bool buildReady() const;
    [[nodiscard]] QVariantMap toMap() const;
};

// Child processes of this GUI application get no console window of their own
// (Windows); on other hosts they start a new process group so a stop reaches
// the whole tree.
void configure_child(QProcess& process);

// Blocking: run it on a worker thread. devEnvironment: "auto" or "inherit".
// root: the project or package folder, whose tools/ directory is searched first.
Toolchain detect_toolchain(const QString& python_override, const QString& dev_environment,
                           const QStringList& build_tools, const QString& root);
} // namespace nl
