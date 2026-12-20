// n64-native desktop launcher: a library of the user's cartridges and PIF dumps, with
// Prepare and Play driving scripts/client.py (offline AOT, then a native session in its
// own window). It does not emulate, decode or imitate any console interface.
#include "automation.hpp"
#include "console.hpp"
#include "icon_provider.hpp"
#include "launcher.hpp"
#include "toolchain.hpp"
#include "translation.hpp"

#include <QAction>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QStyleHints>
#include <QTextStream>
#include <QUrl>

namespace {
// The project root: the directory holding scripts/client.py, searched upwards from the
// executable (a package keeps it beside the launcher; build trees live inside the checkout).
QString project_root(const QString& override) {
    const auto is_root = [](const QDir& dir) { return QFileInfo::exists(dir.filePath(QStringLiteral("scripts/client.py"))); };
    if (!override.isEmpty()) return QDir(override).absolutePath();
    QDir dir(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 8; ++depth) {
        if (is_root(dir)) return dir.absolutePath();
        if (!dir.cdUp()) break;
    }
    return QDir(QStringLiteral(LAUNCHER_PROJECT_ROOT)).absolutePath();
}

#ifdef N64_ACHIEVEMENTS
// The CLI's account command shows the native sign-in dialog; one at a time, off the GUI thread.
void install_achievement_account(QQmlApplicationEngine& engine, const QString& cli) {
    auto* action = new QAction(&engine);
    action->setEnabled(!cli.isEmpty());
    QObject::connect(action, &QAction::triggered, &engine, [action, cli] {
        if (!action->isEnabled()) return;
        action->setEnabled(false);
        auto* process = new QProcess(action);
        nl::configure_child(*process);
        process->setProcessChannelMode(QProcess::ForwardedChannels);
        process->setWorkingDirectory(QFileInfo(cli).absolutePath());
        const auto done = [action, process] {
            action->setEnabled(true);
            process->deleteLater();
        };
        QObject::connect(process, &QProcess::finished, action, done);
        QObject::connect(process, &QProcess::errorOccurred, action, [done](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) done();
        });
        process->start(cli, {QStringLiteral("achievements")});
    });
    engine.rootContext()->setContextProperty(QStringLiteral("AchievementAccount"), action);
}
#endif
} // namespace

int main(int argc, char* argv[]) {
    bool self_test = false;
    for (int i = 1; i < argc; ++i) {
        if (QByteArray(argv[i]) == "--automate") nl::install_automation_message_handler();
        self_test |= QByteArray(argv[i]) == "--self-test";
    }
    // The package check loads the real interface without showing a window.
    if (self_test) qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("n64-native"));
    QGuiApplication::setOrganizationName(QStringLiteral("n64-native"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("n64-native"));
    QGuiApplication::setApplicationVersion(QStringLiteral(LAUNCHER_VERSION));
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/assets/app-icon.svg")));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
#endif
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("n64-native desktop launcher"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption root_option({QStringLiteral("root")}, QStringLiteral("Project folder (default: found from the executable)."), QStringLiteral("dir"));
    const QCommandLineOption data_dir({QStringLiteral("data-dir")}, QStringLiteral("Library and settings directory (default: <root>/.local/launcher)."), QStringLiteral("dir"));
    const QCommandLineOption python({QStringLiteral("python")}, QStringLiteral("Python interpreter for the project's scripts."), QStringLiteral("path"));
    const QCommandLineOption automate({QStringLiteral("automate")}, QStringLiteral("Scripted run: import, visit every page, verify persistence, exit."));
    const QCommandLineOption self_test_option({QStringLiteral("self-test")}, QStringLiteral("Load the interface offscreen, check the installation and exit."));
    const QCommandLineOption import_option({QStringLiteral("import")}, QStringLiteral("File or folder to import (automation)."), QStringLiteral("path"));
    const QCommandLineOption screenshots({QStringLiteral("screenshots")}, QStringLiteral("Capture every page to PNG files (automation)."), QStringLiteral("dir"));
    const QCommandLineOption expect_entries({QStringLiteral("expect-entries")}, QStringLiteral("Persisted entries expected (automation)."), QStringLiteral("n"));
    const QCommandLineOption expect_ready({QStringLiteral("expect-ready")}, QStringLiteral("Ready entries expected (automation)."), QStringLiteral("n"));
    const QCommandLineOption job({QStringLiteral("job")}, QStringLiteral("prepare:<id> or play:<id> after the UI checks (automation)."), QStringLiteral("mode:id"));
    const QCommandLineOption window_size({QStringLiteral("window-size")}, QStringLiteral("Initial window size WxH."), QStringLiteral("size"));
    parser.addOptions({root_option, data_dir, python, automate, self_test_option, import_option, screenshots, expect_entries,
                       expect_ready, job, window_size});
    parser.process(app);

    const QString root = project_root(parser.value(root_option));
    QString data = parser.value(data_dir);
    if (data.isEmpty()) data = QDir(nl::cli_data_dir(root)).filePath(QStringLiteral("launcher"));
    nl::Launcher launcher(root, QDir(data).absolutePath(), parser.value(python));
    launcher.setSeedFolders(!parser.isSet(automate) && !self_test);
    qmlRegisterSingletonInstance("NativeLauncher.Backend", 1, 0, "Launcher", &launcher);
    qmlRegisterUncreatableType<nl::EntryFilterModel>("NativeLauncher.Backend", 1, 0, "EntryFilterModel", QStringLiteral("backend"));
    qmlRegisterUncreatableType<nl::LogModel>("NativeLauncher.Backend", 1, 0, "LogModel", QStringLiteral("backend"));

    QQmlApplicationEngine engine;
#ifdef N64_ACHIEVEMENTS
    install_achievement_account(engine, nl::console::cli_path(root));
#endif
    nl::Translation translation;
    QString applied;
    const auto translate = [&] {
        const QString language = launcher.language();
        if (language == applied) return;
        applied = language;
        translation.setPortuguese(language == QLatin1String("pt-BR") ||
                                  (language == QLatin1String("auto") && QLocale::system().language() == QLocale::Portuguese));
        engine.retranslate();
    };
    app.installTranslator(&translation);
    QObject::connect(&launcher, &nl::Launcher::settingsChanged, &engine, translate);
    translate();
    engine.addImageProvider(QStringLiteral("icon"), new nl::IconProvider);
    QSize initial(1360, 860);
    if (parser.isSet(window_size)) {
        const auto parts = parser.value(window_size).split(QLatin1Char('x'));
        if (parts.size() == 2) initial = QSize(parts[0].toInt(), parts[1].toInt());
    }
    engine.rootContext()->setContextProperty(QStringLiteral("initialWindowSize"), initial);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/NativeLauncher/qml/Main.qml")));
    if (engine.rootObjects().isEmpty()) return 1;

    if (self_test) {
        // An installation needs the CLI, the client and its developer shell, and the probe.
        QStringList missing;
        if (nl::console::cli_path(root).isEmpty()) missing << QStringLiteral("n64-native");
        for (const auto& relative : {QStringLiteral("scripts/client.py"), QStringLiteral("scripts/devshell.cmd"), QStringLiteral("launcher/probe.py")})
            if (!QFileInfo::exists(QDir(root).filePath(relative))) missing << relative;
        QTextStream(stdout) << "self-test: " << (missing.isEmpty() ? QStringLiteral("ok") : QStringLiteral("missing ") + missing.join(QStringLiteral(", ")))
                            << Qt::endl;
        return missing.isEmpty() ? 0 : 3;
    }
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &launcher, [&launcher] { launcher.flush(); });

    launcher.initialize();
    std::unique_ptr<nl::Automation> automation;
    if (parser.isSet(automate)) {
        nl::AutomationOptions options;
        options.imports = parser.values(import_option);
        options.screenshot_dir = parser.value(screenshots);
        options.expect_entries = parser.isSet(expect_entries) ? parser.value(expect_entries).toInt() : -1;
        options.expect_ready = parser.isSet(expect_ready) ? parser.value(expect_ready).toInt() : -1;
        if (parser.isSet(job)) {
            options.job_mode = parser.value(job).section(QLatin1Char(':'), 0, 0);
            options.job_id = parser.value(job).section(QLatin1Char(':'), 1);
        }
        automation = std::make_unique<nl::Automation>(launcher, engine, options);
        automation->start();
    }
    return app.exec();
}
