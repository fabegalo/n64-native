#include "automation.hpp"

#include "entry_model.hpp"
#include "launcher.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace nl {
namespace {
std::atomic<int> qml_warnings{0};

void automation_message(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    const char* name = "debug";
    switch (type) {
    case QtInfoMsg: name = "info"; break;
    case QtWarningMsg: name = "warning"; break;
    case QtCriticalMsg: name = "critical"; break;
    case QtFatalMsg: name = "fatal"; break;
    default: break;
    }
    const bool from_qml = message.contains(QLatin1String("qrc:/")) || message.contains(QLatin1String(".qml")) ||
                          (context.file != nullptr && QByteArray(context.file).endsWith(".qml"));
    if (type != QtDebugMsg && type != QtInfoMsg && from_qml) ++qml_warnings;
    std::fprintf(stderr, "qt %s: %s\n", name, message.toUtf8().constData());
    std::fflush(stderr);
    if (type == QtFatalMsg) std::abort();
}
QTextStream& out() {
    static QTextStream stream(stdout);
    return stream;
}
QQuickWindow* window_of(QQmlApplicationEngine& engine) {
    const auto roots = engine.rootObjects();
    return roots.isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(roots.first());
}
} // namespace

void install_automation_message_handler() { qInstallMessageHandler(automation_message); }

Automation::Automation(Launcher& launcher, QQmlApplicationEngine& engine, AutomationOptions options, QObject* parent)
    : QObject(parent), launcher_(launcher), engine_(engine), options_(std::move(options)) {
    pages_ = {QStringLiteral("home"), QStringLiteral("library"), QStringLiteral("library-detail"), QStringLiteral("library-list"),
              QStringLiteral("firmware"), QStringLiteral("settings"), QStringLiteral("about")};
}

void Automation::start() {
    out() << "automation: data directory " << QDir::toNativeSeparators(launcher_.dataDir()) << Qt::endl;
    wait_idle([this] {
        const int entries = launcher_.gameCount() + launcher_.firmware()->count();
        out() << "automation: loaded " << entries << " entries (" << launcher_.gameCount() << " games)" << Qt::endl;
        const QString word = QCoreApplication::translate("Main", "Library");
        if ((launcher_.language() == QLatin1String("pt-BR") && word == QLatin1String("Library")) ||
            (launcher_.language() == QLatin1String("en") && word != QLatin1String("Library")))
            fail(QStringLiteral("the saved language was not applied"));
        if (!launcher_.toolchain().value(QStringLiteral("pythonReady")).toBool())
            fail(QStringLiteral("Python was not found: ") + launcher_.toolchain().value(QStringLiteral("problem")).toString());
        if (!options_.imports.isEmpty()) launcher_.importPaths(options_.imports);
        wait_idle([this] {
            if (!options_.imports.isEmpty()) check_saves();
            step();
        });
    });
}

// Save export, import and backup on a cartridge's save file in the CLI data folder
// (<data>/saves/<sha256>.eep). An existing save is never touched; the check removes what it created.
void Automation::check_saves() {
    QString id;
    for (int row = 0; row < launcher_.games()->count() && id.isEmpty(); ++row) {
        const auto e = launcher_.entry(launcher_.games()->idAt(row));
        if (e.value(QStringLiteral("status")).toString() == QLatin1String("ready") && !e.value(QStringLiteral("sha256")).toString().isEmpty())
            id = e.value(QStringLiteral("id")).toString();
    }
    if (id.isEmpty()) return fail(QStringLiteral("save check: no cartridge in the library"));
    const QDir folder(QDir(launcher_.cliDataDir()).filePath(QStringLiteral("saves")));
    const QString save = folder.filePath(launcher_.entry(id).value(QStringLiteral("sha256")).toString() + QStringLiteral(".eep"));
    if (QFileInfo::exists(save)) return fail(QStringLiteral("save check: refusing to touch an existing save ") + save);
    const auto put = [](const QString& path, const QByteArray& data) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
    };
    const auto get = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QString exported = save + QStringLiteral(".exported"), wrong = save + QStringLiteral(".wrong"),
                  incoming = save + QStringLiteral(".incoming");
    const QByteArray original(512, 'A'), replacement(512, 'B');
    if (!QDir().mkpath(folder.path()) || !put(save, original) || !put(incoming, replacement) || !put(wrong, QByteArray(513, 'C')))
        return fail(QStringLiteral("save check: cannot write test files"));
    const auto cleanup = [&] {
        for (const auto& name : folder.entryList({QFileInfo(save).fileName() + QStringLiteral("*")})) QFile::remove(folder.filePath(name));
    };
    if (!launcher_.saveData(id).value(QStringLiteral("available")).toBool()) fail(QStringLiteral("save check: save not found"));
    if (!launcher_.exportSave(id, QUrl::fromLocalFile(exported)) || get(exported) != original) fail(QStringLiteral("save check: export"));
    if (launcher_.importSave(id, QUrl::fromLocalFile(wrong)) || get(save) != original)
        fail(QStringLiteral("save check: a save of another size was imported"));
    if (!launcher_.importSave(id, QUrl::fromLocalFile(incoming)) || get(save) != replacement) fail(QStringLiteral("save check: import"));
    const auto backups = folder.entryList({QFileInfo(save).fileName() + QStringLiteral(".*.bak")});
    if (backups.size() != 1 || get(folder.filePath(backups.value(0))) != original) fail(QStringLiteral("save check: no backup of the previous save"));
    cleanup();
    out() << "automation: saves ok" << Qt::endl;
}

void Automation::wait_idle(const std::function<void()>& next, int timeout_ms) {
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    auto timer = new QTimer(this);
    timer->setInterval(50);
    auto idle_ticks = std::make_shared<int>(0);
    connect(timer, &QTimer::timeout, this, [this, timer, clock, idle_ticks, next, timeout_ms] {
        if (launcher_.loaded() && launcher_.pendingTasks() == 0 && !launcher_.jobRunning()) ++*idle_ticks;
        else *idle_ticks = 0;
        if (*idle_ticks >= 3) {
            timer->stop();
            timer->deleteLater();
            next();
        } else if (clock->elapsed() > timeout_ms) {
            timer->stop();
            timer->deleteLater();
            fail(QStringLiteral("timed out waiting for background work"));
            finish();
        }
    });
    timer->start();
}

void Automation::step() {
    auto* window = window_of(engine_);
    if (window == nullptr) {
        fail(QStringLiteral("no window"));
        return finish();
    }
    if (pages_.isEmpty()) return run_job();
    const QString page = pages_.takeFirst();
    QVariant ok;
    if (!QMetaObject::invokeMethod(window, "automationShow", Q_RETURN_ARG(QVariant, ok), Q_ARG(QVariant, page)) || !ok.toBool())
        fail(QStringLiteral("page '%1' could not be shown").arg(page));
    QTimer::singleShot(options_.screenshot_dir.isEmpty() ? 150 : 900, this, [this, page] {
        auto* current = window_of(engine_);
        const QString shown = current ? current->property("currentPageName").toString() : QString();
        if (!page.startsWith(shown)) fail(QStringLiteral("expected page '%1', window shows '%2'").arg(page, shown));
        else out() << "automation: page " << page << " ok" << Qt::endl;
        capture(page);
        step();
    });
}

void Automation::run_job() {
    if (options_.job_id.isEmpty()) return finish();
    const QString id = options_.job_id;
    options_.job_id.clear();
    const bool started = options_.job_mode == QLatin1String("play") ? launcher_.play(id) : launcher_.prepare(id);
    if (!started) {
        fail(QStringLiteral("job refused: ") + launcher_.actions(id).value(QStringLiteral("reason")).toString());
        return finish();
    }
    out() << "automation: job started " << id << Qt::endl;
    auto* window = window_of(engine_);
    QVariant ok;
    if (window) QMetaObject::invokeMethod(window, "automationShow", Q_RETURN_ARG(QVariant, ok), Q_ARG(QVariant, QStringLiteral("job")));
    QTimer::singleShot(4000, this, [this] { capture(QStringLiteral("job-running")); });
    wait_idle([this] {
        out() << "automation: job " << launcher_.jobState() << ": " << launcher_.jobMessage() << Qt::endl;
        capture(QStringLiteral("job-finished"));
        if (launcher_.jobState() == QLatin1String("failed")) fail(QStringLiteral("job failed"));
        finish();
    }, 3600000);
}

void Automation::capture(const QString& name) {
    if (options_.screenshot_dir.isEmpty()) return;
    auto* window = window_of(engine_);
    if (window == nullptr) return;
    QDir().mkpath(options_.screenshot_dir);
    const QString file = QDir(options_.screenshot_dir).filePath(name + QStringLiteral(".png"));
    const QImage image = window->grabWindow();
    if (image.isNull() || !image.save(file)) fail(QStringLiteral("could not capture %1").arg(file));
    else out() << "automation: captured " << QDir::toNativeSeparators(file) << " (" << image.width() << "x" << image.height() << ")" << Qt::endl;
}

void Automation::fail(const QString& message) {
    ++failures_;
    out() << "automation: FAIL " << message << Qt::endl;
}

void Automation::finish() {
    const QString previous = launcher_.language();
    launcher_.setLanguage(QStringLiteral("pt-BR"));
    if (QCoreApplication::translate("Main", "Library") != QString::fromUtf8("Biblioteca"))
        fail(QStringLiteral("Portuguese translation unavailable"));
    launcher_.setLanguage(QStringLiteral("en"));
    if (QCoreApplication::translate("Main", "Library") != QStringLiteral("Library"))
        fail(QStringLiteral("English translation unavailable"));
    launcher_.setLanguage(previous);

    launcher_.flush();
    // The library read back from disk is what the next start restores.
    QFile file(QDir(launcher_.dataDir()).filePath(QStringLiteral("library.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        fail(QStringLiteral("library.json was not written"));
    } else {
        const auto entries = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("entries")).toArray();
        int ready = 0;
        for (const auto& value : entries) ready += value.toObject().value(QStringLiteral("status")).toString() == QLatin1String("ready");
        out() << "automation: persisted " << entries.size() << " entries (" << ready << " ready)" << Qt::endl;
        if (options_.expect_entries >= 0 && entries.size() != options_.expect_entries)
            fail(QStringLiteral("expected %1 persisted entries").arg(options_.expect_entries));
        if (options_.expect_ready >= 0 && ready != options_.expect_ready)
            fail(QStringLiteral("expected %1 ready entries").arg(options_.expect_ready));
    }
    if (const int warnings = qml_warnings.load(); warnings > 0) fail(QStringLiteral("%1 QML warning(s) reported").arg(warnings));
    out() << (failures_ == 0 ? "automation: passed" : "automation: failed") << Qt::endl;
    QCoreApplication::exit(failures_ == 0 ? 0 : 1);
}
} // namespace nl
