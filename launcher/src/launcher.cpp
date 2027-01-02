#include "launcher.hpp"

#include "console.hpp"

#include <QClipboard>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>

#ifndef Q_OS_WIN
#include <csignal>
#include <sys/types.h>
#endif

namespace nl {
namespace {
constexpr int kLibrarySchema = 1;
constexpr int kProbeBatch = 24;
constexpr int kScanLimit = 20000;

qint64 now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

QJsonObject read_json(const QString& path, bool* newer = nullptr, int schema = kLibrarySchema) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    if (newer) *newer = object.value(QStringLiteral("schema")).toInt(schema) > schema;
    return object;
}

bool write_json(const QString& path, const QJsonObject& object) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    return file.commit();
}

QString local_path(const QUrl& url) {
    if (url.isLocalFile()) return url.toLocalFile();
    return url.scheme().isEmpty() ? url.toString() : QString();
}
} // namespace

Launcher::Launcher(QString root, QString data_dir, QString python_override, QObject* parent)
    : QObject(parent), root_(std::move(root)), data_dir_(std::move(data_dir)), python_override_(std::move(python_override)),
      covers_(data_file(QStringLiteral("cover-cache")), cover_network_) {
    packaged_ = is_package(root_);
    cli_data_ = cli_data_dir(root_);
    games_ = std::make_unique<EntryFilterModel>(&model_);
    recent_ = std::make_unique<EntryFilterModel>(&model_);
    recent_->setSortMode(QStringLiteral("recent"));
    recent_->setLimit(12);
    firmware_ = std::make_unique<EntryFilterModel>(&model_);
    firmware_->setKind(QStringLiteral("firmware"));
    firmware_->setSortMode(QStringLiteral("usable"));
    connect(&covers_, &CoverCache::ready, this, [this](const QString& id, const QString& hash, const QString& file) {
        const auto* found = model_.find(id);
        if (!found || found->sha256.toLower() != hash || found->kind != QLatin1String("game") ||
            (found->status != QLatin1String("ready") && found->status != QLatin1String("unsupported"))) return;
        QString cover = find_cover(found->path);
        if (cover.isEmpty()) cover = QUrl::fromLocalFile(file).toString();
        if (cover != found->cover) {
            model_.setCover(id, cover);
            changed();
        }
    });
    pool_.setMaxThreadCount(2);
    save_timer_.setSingleShot(true);
    save_timer_.setInterval(400);
    connect(&save_timer_, &QTimer::timeout, this, &Launcher::save_now);
    kill_timer_.setSingleShot(true);
    kill_timer_.setInterval(5000);
    connect(&kill_timer_, &QTimer::timeout, this, [this] { kill_tree(true); });
}

Launcher::~Launcher() {
    pool_.waitForDone();
    if (probe_) probe_->kill();
}

// ---------------------------------------------------------------- persistence

QString Launcher::data_file(const QString& name) const { return QDir(data_dir_).filePath(name); }

void Launcher::initialize() {
    QDir().mkpath(data_dir_);
    settings_ = read_json(data_file(QStringLiteral("settings.json")));
    emit settingsChanged(); // the window already exists with the defaults
    covers_.setEnabled(downloadCovers());
    const auto library = read_json(data_file(QStringLiteral("library.json")), &readonly_);
    QVector<Entry> entries;
    QSet<QString> seen;
    for (const auto& value : library.value(QStringLiteral("entries")).toArray()) {
        Entry e = entry_from_json(value.toObject());
        if (e.path.isEmpty() || seen.contains(e.id)) continue;
        seen.insert(e.id);
        entries.push_back(e);
    }
    model_.reset(entries);
    // First start: the project's own content folders, where the README puts files.
    if (!settings_.contains(QStringLiteral("folders"))) {
        QJsonArray folders;
        for (const auto& relative : seed_folders_ ? console::default_folders() : QStringList{}) {
            const QString folder = QDir(content_root()).filePath(relative);
            if (packaged_) QDir().mkpath(folder); // a package's empty content folders, outside the package
            if (QFileInfo(folder).isDir()) folders.push_back(QDir::cleanPath(folder));
        }
        settings_.insert(QStringLiteral("folders"), folders);
        save_settings();
    }
    loaded_ = true;
    emit loadedChanged();
    changed();
    checkToolchain();
    refresh_files();
    if (scanOnStart() && !folders().isEmpty()) scan(folders(), false);
}

void Launcher::flush() {
    if (save_timer_.isActive()) save_now();
    if (process_ && job_mode_ == QLatin1String("play")) kill_tree(false);
}

void Launcher::schedule_save() { save_timer_.start(); }

void Launcher::save_now() {
    save_timer_.stop();
    if (readonly_) return;
    QJsonArray entries;
    for (const auto& e : model_.entries()) entries.push_back(to_json(e));
    if (!write_json(data_file(QStringLiteral("library.json")),
                    {{QStringLiteral("schema"), kLibrarySchema}, {QStringLiteral("entries"), entries}}))
        emit notify(QStringLiteral("error"), QStringLiteral("The library could not be saved"), data_file(QStringLiteral("library.json")), {});
}

void Launcher::save_settings() {
    settings_.insert(QStringLiteral("schema"), 1);
    write_json(data_file(QStringLiteral("settings.json")), settings_);
}

void Launcher::changed() {
    ++revision_;
    emit revisionChanged();
}

// ---------------------------------------------------------------- importing

void Launcher::importUrls(const QList<QUrl>& urls) {
    QStringList paths;
    for (const auto& url : urls)
        if (const auto path = local_path(url); !path.isEmpty()) paths << path;
    importPaths(paths);
}

void Launcher::importPaths(const QStringList& paths) {
    if (!paths.isEmpty()) scan(paths, true);
}

void Launcher::addFolder(const QUrl& url) {
    const QString folder = QDir::cleanPath(local_path(url));
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) return;
    QStringList list = folders();
    if (!list.contains(folder, Qt::CaseInsensitive)) {
        list << folder;
        settings_.insert(QStringLiteral("folders"), QJsonArray::fromStringList(list));
        save_settings();
        emit settingsChanged();
    }
    scan({folder}, true);
}

void Launcher::removeFolder(const QString& folder) {
    QStringList list = folders();
    list.removeAll(folder);
    settings_.insert(QStringLiteral("folders"), QJsonArray::fromStringList(list));
    save_settings();
    emit settingsChanged();
}

void Launcher::rescan() {
    refresh_files();
    scan(folders(), true);
}

// Bounded recursive walk on a worker thread; the UI thread only applies results.
void Launcher::scan(const QStringList& paths, bool announce) {
    if (paths.isEmpty()) return;
    ++scans_;
    emit activityChanged();
    const QStringList suffixes = console::scan_suffixes();
    pool_.start([this, paths, suffixes, announce] {
        QStringList files, rejected;
        for (const auto& path : paths) {
            const QFileInfo info(path);
            if (info.isFile()) {
                files << info.absoluteFilePath();
                continue;
            }
            if (!info.isDir()) {
                rejected << path;
                continue;
            }
            QDirIterator it(path, QDir::Files | QDir::Readable | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
            while (it.hasNext() && files.size() < kScanLimit) {
                const QFileInfo file(it.next());
                if (suffixes.contains(file.suffix().toLower())) files << file.absoluteFilePath();
            }
        }
        QMetaObject::invokeMethod(this, [this, files, rejected, announce] {
            --scans_;
            emit activityChanged();
            add_files(files, rejected, announce);
        }, Qt::QueuedConnection);
    });
}

void Launcher::add_files(const QStringList& files, const QStringList& rejected, bool announce) {
    QStringList queue;
    int added = 0, known = 0;
    const QStringList suffixes = console::scan_suffixes();
    for (const auto& path : files) {
        const QFileInfo info(path);
        const QString id = entry_id(path);
        if (const Entry* existing = model_.find(id)) {
            ++known;
            if (existing->status == QLatin1String("missing") || existing->size != info.size() ||
                existing->modified != info.lastModified().toMSecsSinceEpoch())
                queue << id;
            continue;
        }
        Entry e;
        e.id = id;
        e.path = QDir::cleanPath(info.absoluteFilePath());
        e.title = info.completeBaseName();
        e.added = now_ms();
        e.size = info.size();
        e.modified = info.lastModified().toMSecsSinceEpoch();
        model_.upsert(e);
        if (announce && !suffixes.contains(info.suffix().toLower())) transient_.insert(id);
        queue << id;
        ++added;
    }
    if (announce) {
        if (added > 0)
            emit notify(QStringLiteral("success"), QStringLiteral("Added %1 item(s) to the library"),
                        QStringLiteral("Files stay where they are; they are being identified now."), QString::number(added));
        else if (known > 0)
            emit notify(QStringLiteral("info"), QStringLiteral("Already in your library"),
                        QStringLiteral("Changed files are identified again."), {});
        else
            emit notify(QStringLiteral("warning"), QStringLiteral("Nothing to add"),
                        rejected.isEmpty() ? QStringLiteral("No supported files were found.") : rejected.join(QLatin1Char('\n')), {});
    }
    if (added > 0) {
        changed();
        schedule_save();
    }
    queue_probe(queue);
}

void Launcher::request_cover(const Entry& entry) {
    if (entry.cover.isEmpty() && entry.kind == QLatin1String("game") &&
        (entry.status == QLatin1String("ready") || entry.status == QLatin1String("unsupported")))
        covers_.request(entry.id, entry.path, entry.sha256);
}

// Files that vanished become "missing"; changed ones are identified again.
void Launcher::refresh_files() {
    QStringList queue;
    for (Entry e : model_.entries()) {
        const QFileInfo info(e.path);
        if (!info.isFile()) {
            if (e.status != QLatin1String("missing")) {
                e.status = QStringLiteral("missing");
                model_.upsert(e);
            }
            continue;
        }
        const QString cover = find_cover(e.path);
        if (cover != e.cover) {
            e.cover = cover;
            model_.upsert(e);
        }
        if (e.status == QLatin1String("pending") || e.status == QLatin1String("missing") || e.size != info.size() ||
            e.modified != info.lastModified().toMSecsSinceEpoch())
            queue << e.id;
        else
            request_cover(e);
    }
    changed();
    queue_probe(queue);
}

void Launcher::reidentify(const QString& id) { queue_probe({id}); }

// ---------------------------------------------------------------- identification

void Launcher::queue_probe(const QStringList& ids) {
    for (const auto& id : ids) {
        if (probe_pending_.contains(id)) continue;
        const Entry* e = model_.find(id);
        if (!e) continue;
        probe_pending_.insert(id);
        probe_queue_ << e->path;
        if (e->status != QLatin1String("pending")) {
            Entry copy = *e;
            copy.status = QStringLiteral("pending");
            model_.upsert(copy);
        }
    }
    emit activityChanged();
    pump_probes();
}

void Launcher::pump_probes() {
    if (probe_ || probe_queue_.isEmpty() || !toolchain_.checked) return;
    if (!toolchain_.pythonReady()) {
        // Identification needs the project's importer; keep the entries and say why.
        const QStringList batch = probe_queue_;
        probe_queue_.clear();
        finish_probe_batch(batch, toolchain_.problem);
        return;
    }
    const QStringList batch = probe_queue_.mid(0, kProbeBatch);
    probe_queue_ = probe_queue_.mid(batch.size());
    auto* process = new QProcess(this);
    probe_ = process;
    probe_buffer_.clear();
    configure_child(*process);
    auto env = toolchain_.environment;
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    process->setProcessEnvironment(env);
    process->setWorkingDirectory(root_);
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        probe_buffer_ += process->readAllStandardOutput();
        qsizetype newline;
        while ((newline = probe_buffer_.indexOf('\n')) >= 0) {
            on_probe_line(QString::fromUtf8(probe_buffer_.left(newline)).trimmed());
            probe_buffer_.remove(0, newline + 1);
        }
    });
    auto timeout = new QTimer(process);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, process, &QProcess::kill);
    timeout->start(180000);
    connect(process, &QProcess::finished, this, [this, process, batch] {
        process->deleteLater();
        probe_buffer_ += process->readAllStandardOutput();
        for (const auto& line : QString::fromUtf8(probe_buffer_).split(QLatin1Char('\n')))
            if (!line.trimmed().isEmpty()) on_probe_line(line.trimmed());
        probe_buffer_.clear();
        const QString failure = QString::fromUtf8(process->readAllStandardError()).trimmed().section(QLatin1Char('\n'), -1);
        finish_probe_batch(batch, failure.isEmpty() ? QStringLiteral("The importer did not report this file") : failure);
        probe_ = nullptr;
        pump_probes();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process, batch](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        process->deleteLater();
        finish_probe_batch(batch, QStringLiteral("Python could not be started"));
        probe_ = nullptr;
        pump_probes();
    });
    QStringList arguments = toolchain_.python.mid(1);
    arguments << QDir(root_).filePath(QStringLiteral("launcher/probe.py")) << batch;
    process->start(toolchain_.python.first(), arguments);
}

// Entries of a batch that got no record: identification failed for a stated reason.
void Launcher::finish_probe_batch(const QStringList& batch, const QString& failure) {
    for (const auto& path : batch) {
        const QString id = entry_id(path);
        if (!probe_pending_.remove(id)) continue;
        if (const Entry* e = model_.find(id)) {
            Entry copy = *e;
            copy.status = QStringLiteral("invalid");
            copy.error = failure;
            model_.upsert(copy);
        }
    }
    emit activityChanged();
    changed();
    schedule_save();
}

void Launcher::on_probe_line(const QString& line) {
    const auto record = QJsonDocument::fromJson(line.toUtf8()).object();
    const QString path = record.value(QStringLiteral("path")).toString();
    if (path.isEmpty()) return;
    const QString id = entry_id(path);
    probe_pending_.remove(id);
    emit activityChanged();
    const Entry* found = model_.find(id);
    if (!found) return;
    // A file that belongs to another entry (a disc's track) is not listed on its own.
    if (record.value(QStringLiteral("skip")).toBool()) {
        transient_.remove(id);
        model_.remove(id);
        changed();
        schedule_save();
        return;
    }
    Entry e = *found;
    apply_probe(e, record);
    const QFileInfo info(e.path);
    e.size = info.size();
    e.modified = info.lastModified().toMSecsSinceEpoch();
    e.cover = find_cover(e.path);
    if (transient_.remove(id) && e.status == QLatin1String("invalid")) {
        model_.remove(id);
        emit notify(QStringLiteral("warning"), QStringLiteral("%1 was not recognized"), e.error, info.fileName());
    } else {
        model_.upsert(e);
        request_cover(e);
    }
    changed();
    schedule_save();
}

// ---------------------------------------------------------------- library edits

void Launcher::removeEntry(const QString& id) {
    if (process_ && job_entry_ == id) return;
    if (model_.remove(id)) {
        emit entryRemoved(id);
        changed();
        schedule_save();
    }
}

void Launcher::setFavorite(const QString& id, bool favorite) {
    if (const Entry* e = model_.find(id)) {
        Entry copy = *e;
        copy.favorite = favorite;
        model_.upsert(copy);
        changed();
        schedule_save();
    }
}

void Launcher::renameEntry(const QString& id, const QString& title) {
    if (const Entry* e = model_.find(id)) {
        Entry copy = *e;
        copy.customTitle = title.trimmed() == e->title ? QString() : title.trimmed();
        model_.upsert(copy);
        changed();
        schedule_save();
    }
}

QVariantMap Launcher::entry(const QString& id) const {
    const Entry* e = model_.find(id);
    return e ? e->toMap() : QVariantMap{};
}

void Launcher::setActiveFirmware(const QString& role, const QString& id) {
    auto active = settings_.value(QStringLiteral("activeFirmware")).toObject();
    active.insert(role, id);
    settings_.insert(QStringLiteral("activeFirmware"), active);
    save_settings();
    changed();
}

// ---------------------------------------------------------------- state for the UI

QVariantMap Launcher::brand() const { return console::brand(); }
QString Launcher::version() const { return QStringLiteral(LAUNCHER_VERSION); }
QString Launcher::platformName() const {
    return QSysInfo::prettyProductName() + QStringLiteral(" · ") + QSysInfo::currentCpuArchitecture();
}
bool Launcher::hostSupported() const { return console::host_supported(); }
QStringList Launcher::fileFilters() const { return console::file_filters(); }
QString Launcher::monoFamily() const {
    static const QString family = [] {
        const QStringList preferred{QStringLiteral("Cascadia Mono"), QStringLiteral("JetBrains Mono"), QStringLiteral("SF Mono"),
                                    QStringLiteral("Menlo"), QStringLiteral("Consolas"), QStringLiteral("DejaVu Sans Mono")};
        const QStringList available = QFontDatabase::families();
        for (const auto& name : preferred)
            if (available.contains(name)) return name;
        return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    }();
    return family;
}

int Launcher::gameCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game");
    return n;
}
int Launcher::readyCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game") && e.ready();
    return n;
}
int Launcher::preparedCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game") && e.preparedAt > 0;
    return n;
}
int Launcher::attentionCount() const {
    int n = 0;
    for (const auto& e : model_.entries())
        n += e.kind == QLatin1String("game") && !e.ready() && e.status != QLatin1String("pending");
    return n;
}
int Launcher::favoriteCount() const {
    int n = 0;
    for (const auto& e : model_.entries()) n += e.kind == QLatin1String("game") && e.favorite;
    return n;
}

QVariantList Launcher::firmwareSlots() const {
    return console::firmware_slots(model_.entries(), settings_.value(QStringLiteral("activeFirmware")).toObject().toVariantMap(), content_root());
}

bool Launcher::firmwareReady() const {
    for (const auto& slot : firmwareSlots())
        if (!slot.toMap().value(QStringLiteral("ready")).toBool() && !slot.toMap().value(QStringLiteral("optional")).toBool())
            return false;
    return true;
}

QVariantMap Launcher::lastPlayed() const {
    const Entry* best = nullptr;
    for (const auto& e : model_.entries())
        if (e.kind == QLatin1String("game") && e.lastPlayed > 0 && (!best || e.lastPlayed > best->lastPlayed)) best = &e;
    return best ? best->toMap() : QVariantMap{};
}

QVariantMap Launcher::toolchain() const { return toolchain_.toMap(); }

QVariantMap Launcher::actions(const QString& id) const {
    const auto result = [](bool ok, const QString& reason) {
        return QVariantMap{{QStringLiteral("canPrepare"), ok}, {QStringLiteral("canPlay"), ok}, {QStringLiteral("reason"), reason}};
    };
    const Entry* e = model_.find(id);
    if (!e) return result(false, QStringLiteral("Not in the library"));
    if (process_ && job_entry_ == id) return result(false, job_mode_ == QLatin1String("play") ? QStringLiteral("The session is running")
                                                                                             : QStringLiteral("Preparing now"));
    if (e->status == QLatin1String("pending")) return result(false, QStringLiteral("Still being identified"));
    if (e->status == QLatin1String("missing")) return result(false, QStringLiteral("The file is missing: reconnect its drive or remove the entry"));
    if (e->status == QLatin1String("invalid")) return result(false, QStringLiteral("The file was not recognized by the importer"));
    if (e->status == QLatin1String("unsupported")) return result(false, QStringLiteral("This hardware profile is not implemented by the native machine yet"));
    if (!console::host_supported())
        return result(false, QStringLiteral("Native sessions currently require Windows x64; this host's adapter is not implemented"));
    const auto command = console::command(*e, QStringLiteral("play"), model_.entries(),
                                          settings_.value(QStringLiteral("activeFirmware")).toObject().toVariantMap(), settings_, root_);
    if (!command.error.isEmpty()) return result(false, command.error);
    if (!toolchain_.checked || toolchain_checking_) return result(false, QStringLiteral("Checking tools…"));
    if (!toolchain_.buildReady() && !toolchain_.autoSetup) return result(false, toolchain_.problem);
    if (process_) return result(false, QStringLiteral("Another job is running"));
    return result(true, {});
}

// ---------------------------------------------------------------- toolchain

void Launcher::checkToolchain() {
    if (toolchain_checking_) {
        toolchain_recheck_ = true;
        return;
    }
    toolchain_checking_ = true;
    emit toolchainChanged();
    emit activityChanged();
    const QString python = python_override_.isEmpty() ? pythonPath() : python_override_;
    const QString dev = devEnvironment();
    const QStringList configured_tools = console::build_tools();
    pool_.start([this, python, dev, configured_tools] {
        Toolchain result = detect_toolchain(python, dev, configured_tools, root_);
        QMetaObject::invokeMethod(this, [this, result] {
            toolchain_ = result;
            toolchain_checking_ = false;
            emit toolchainChanged();
            emit activityChanged();
            changed();
            if (toolchain_recheck_) {
                toolchain_recheck_ = false;
                checkToolchain();
                return;
            }
            // Entries that could not be identified without Python get another try.
            QStringList retry;
            for (const auto& e : model_.entries())
                if (e.status == QLatin1String("pending") || (e.status == QLatin1String("invalid") && e.details.isEmpty() &&
                                                             e.error.contains(QLatin1String("Python"))))
                    retry << e.id;
            for (const auto& id : retry) probe_pending_.remove(id);
            probe_queue_.clear();
            queue_probe(retry);
        }, Qt::QueuedConnection);
    });
}

void Launcher::setPythonPath(const QUrl& file) {
    settings_.insert(QStringLiteral("pythonPath"), QDir::toNativeSeparators(local_path(file)));
    save_settings();
    emit settingsChanged();
    checkToolchain();
}

void Launcher::clearPythonPath() {
    settings_.remove(QStringLiteral("pythonPath"));
    save_settings();
    emit settingsChanged();
    checkToolchain();
}


// ---------------------------------------------------------------- jobs

// ---------------------------------------------------------------- saves

// Same location as the client (scripts/sram.py): one raw file per cartridge, SRAM or EEPROM.
QString Launcher::save_path(const Entry& e) const {
    for (const auto& suffix : {QStringLiteral(".sra"), QStringLiteral(".eep")}) {
        const QString path = QDir(cli_data_).filePath(QStringLiteral("saves/") + e.sha256 + suffix);
        if (QFileInfo::exists(path)) return path;
    }
    return {};
}

QVariantMap Launcher::saveData(const QString& id) const {
    const Entry* e = model_.find(id);
    if (!e || e->kind != QLatin1String("game") || e->sha256.isEmpty()) return {{QStringLiteral("available"), false}};
    const QFileInfo info(save_path(*e));
    if (!info.isFile()) return {{QStringLiteral("available"), false}};
    return {{QStringLiteral("available"), true},
            {QStringLiteral("path"), QDir::toNativeSeparators(info.absoluteFilePath())},
            {QStringLiteral("kind"), info.suffix() == QLatin1String("eep") ? QStringLiteral("Serial EEPROM")
                                                                           : QStringLiteral("Battery-backed SRAM")},
            {QStringLiteral("size"), info.size()},
            {QStringLiteral("modified"), static_cast<double>(info.lastModified().toMSecsSinceEpoch())}};
}

bool Launcher::exportSave(const QString& id, const QUrl& file) {
    const Entry* e = model_.find(id);
    QFile source(e ? save_path(*e) : QString());
    QSaveFile target(file.toLocalFile());
    if (!e || !source.open(QIODevice::ReadOnly) || !target.open(QIODevice::WriteOnly) || target.write(source.readAll()) != source.size() ||
        !target.commit()) {
        emit notify(QStringLiteral("error"), QStringLiteral("The save could not be exported"), file.toLocalFile(), {});
        return false;
    }
    emit notify(QStringLiteral("success"), QStringLiteral("Save exported"), QDir::toNativeSeparators(file.toLocalFile()), {});
    return true;
}

// The client rereads the save before each session and replaces it atomically after one, so an
// import is only allowed while no job runs. The previous save stays beside it, timestamped.
bool Launcher::importSave(const QString& id, const QUrl& file) {
    const Entry* e = model_.find(id);
    const auto fail = [this](const QString& title, const QString& message) {
        emit notify(QStringLiteral("error"), title, message, {});
        return false;
    };
    if (process_) return fail(QStringLiteral("Close the running session first"), {});
    const QString path = e ? save_path(*e) : QString();
    QFile current(path), incoming(file.toLocalFile());
    if (!e || !current.open(QIODevice::ReadOnly)) return fail(QStringLiteral("Play the game once so its save memory exists"), {});
    if (!incoming.open(QIODevice::ReadOnly) || incoming.size() != current.size())
        return fail(QStringLiteral("The save must have exactly the same size as the game's memory"), QString::number(current.size()));
    const QByteArray bytes = incoming.readAll();
    current.close(); // Windows cannot replace a file that is still open
    const QString backup = path + QDateTime::currentDateTime().toString(QStringLiteral(".yyyyMMdd-HHmmss")) + QStringLiteral(".bak");
    if (!QFile::copy(path, backup)) return fail(QStringLiteral("The current save could not be backed up"), QDir::toNativeSeparators(backup));
    QSaveFile dataFile(path);
    if (!dataFile.open(QIODevice::WriteOnly) || dataFile.write(bytes) != bytes.size() || !dataFile.commit())
        return fail(QStringLiteral("The save could not be imported"), QDir::toNativeSeparators(path));
    emit notify(QStringLiteral("success"), QStringLiteral("Save imported"), QDir::toNativeSeparators(backup), {});
    changed();
    return true;
}

bool Launcher::prepare(const QString& id) { return start_job(id, QStringLiteral("prepare")); }
bool Launcher::play(const QString& id) { return start_job(id, QStringLiteral("play")); }

bool Launcher::start_job(const QString& id, const QString& mode) {
    const auto state = actions(id);
    const Entry* e = model_.find(id);
    if (!e || !state.value(mode == QLatin1String("play") ? QStringLiteral("canPlay") : QStringLiteral("canPrepare")).toBool()) {
        emit notify(QStringLiteral("warning"), QStringLiteral("Cannot start"), state.value(QStringLiteral("reason")).toString(), {});
        return false;
    }
    const auto command = console::command(*e, mode, model_.entries(),
                                          settings_.value(QStringLiteral("activeFirmware")).toObject().toVariantMap(), settings_, root_);
    auto* process = new QProcess(this);
    process_ = process;
    configure_child(*process);
    auto env = toolchain_.environment;
    env.insert(QStringLiteral("PYTHONUNBUFFERED"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    env.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    for (auto it = command.environment.cbegin(); it != command.environment.cend(); ++it) env.insert(it.key(), it.value());
    process->setProcessEnvironment(env);
    process->setWorkingDirectory(root_);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyReadStandardOutput, this, &Launcher::on_job_output);
    connect(process, &QProcess::finished, this, &Launcher::on_job_finished);
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && process == process_) {
            job_last_error_ = QStringLiteral("Python could not be started");
            on_job_finished(-1, QProcess::CrashExit);
        }
    });

    job_entry_ = id;
    job_title_ = e->displayTitle();
    job_mode_ = mode;
    job_state_ = QStringLiteral("running");
    job_stage_ = console::initial_stage(mode);
    job_message_.clear();
    job_last_error_.clear();
    job_progress_ = -1;
    job_started_ = now_ms();
    job_finished_ = 0;
    job_stopping_ = job_aot_miss_ = job_session_started_ = false;
    job_buffer_.clear();
    job_visible_ = true;
    log_.clear();
    QStringList shown = command.arguments;
    for (auto& argument : shown) argument = QDir::toNativeSeparators(argument);
    log_.append((command.developer_shell ? QStringLiteral("$ scripts\\devshell.cmd python ") : QStringLiteral("$ python ")) +
                shown.join(QLatin1Char(' ')));
    for (auto it = command.environment.cbegin(); it != command.environment.cend(); ++it)
        log_.append(QStringLiteral("# %1=%2").arg(it.key(), it.value()));
    if (toolchain_.environmentSource != QLatin1String("inherited"))
        log_.append(QStringLiteral("# developer environment: ") + toolchain_.environmentSource);

    if (mode == QLatin1String("play")) {
        Entry copy = *e;
        copy.lastPlayed = now_ms();
        ++copy.playCount;
        model_.upsert(copy);
        schedule_save();
    }
#ifdef Q_OS_WIN
    if (packaged_ && toolchain_.autoSetup && command.developer_shell) {
        const auto setup = QDir(root_).filePath(QStringLiteral("scripts/prepare_windows.py"));
        process->start(toolchain_.python.first(), toolchain_.python.mid(1) + QStringList{setup} + command.arguments);
    } else if (command.developer_shell) {
        // Only this fixed command line is parsed by cmd.exe; cartridge and PIF paths travel in
        // the environment. /s strips the outer quotes and keeps the quoted words inside. Plain
        // words stay unquoted: the py launcher only recognizes a bare "-3" as its own switch.
        const auto quote = [](const QString& word) {
            const QString native = QDir::toNativeSeparators(word);
            static const QRegularExpression plain(QStringLiteral(R"(^[\w.:\\/+=-]+$)"));
            return plain.match(native).hasMatch() ? native : QLatin1Char('"') + native + QLatin1Char('"');
        };
        QStringList words{quote(QDir(root_).filePath(QStringLiteral("scripts/devshell.cmd")))};
        for (const auto& word : toolchain_.python + command.arguments) words << quote(word);
        process->setProgram(QStringLiteral("cmd.exe"));
        process->setNativeArguments(QStringLiteral("/d /s /c \"") + words.join(QLatin1Char(' ')) + QLatin1Char('"'));
        process->start();
    } else
#endif
        process->start(toolchain_.python.first(), toolchain_.python.mid(1) + command.arguments);
    emit jobChanged();
    changed();
    return true;
}

void Launcher::on_job_output() {
    if (!process_) return;
    job_buffer_ += process_->readAllStandardOutput();
    bool updated = false;
    static const QRegularExpression ninja(QStringLiteral(R"(^\[(\d+)/(\d+)\])"));
    qsizetype newline;
    while ((newline = job_buffer_.indexOf('\n')) >= 0) {
        QString line = QString::fromUtf8(job_buffer_.left(newline));
        job_buffer_.remove(0, newline + 1);
        line.remove(QLatin1Char('\r'));
        if (line.isEmpty()) continue;
        log_.append(line);
        if (line.contains(QLatin1String("AOT_MISS"))) job_aot_miss_ = true;
        const QString lower = line.toLower();
        if (lower.contains(QLatin1String("error")) || lower.startsWith(QLatin1String("blocked:")) ||
            line.startsWith(brand().value(QStringLiteral("name")).toString() + QLatin1Char(':')))
            if (!line.contains(QLatin1String("session started"))) job_last_error_ = line;
        const QString stage = console::stage(line, job_mode_);
        if (!stage.isEmpty() && stage != job_stage_) {
            job_stage_ = stage;
            job_progress_ = -1;
            if (stage == QLatin1String("Running")) job_session_started_ = true;
            updated = true;
        }
        if (const auto match = ninja.match(line); match.hasMatch()) {
            const double total = match.captured(2).toDouble();
            if (total > 0) job_progress_ = match.captured(1).toDouble() / total;
            updated = true;
        }
    }
    if (updated) emit jobChanged();
}

void Launcher::on_job_finished(int code, QProcess::ExitStatus status) {
    if (!process_) return;
    on_job_output();
    kill_timer_.stop();
    process_->deleteLater();
    process_ = nullptr;
    job_finished_ = now_ms();
    QString result;
    if (job_stopping_) {
        job_state_ = QStringLiteral("stopped");
        job_message_ = job_mode_ == QLatin1String("play") ? QStringLiteral("The session was closed")
                                                          : QStringLiteral("Preparation was cancelled");
        result = QStringLiteral("stopped");
    } else if (job_aot_miss_ || (job_mode_ == QLatin1String("play") && code == 3)) {
        job_state_ = QStringLiteral("aot-miss");
        job_message_ = QStringLiteral("The session stopped at code that was not prepared yet. Prepare again to include "
                                      "the captured code, then start a new session.");
        result = QStringLiteral("aot-miss");
    } else if (status == QProcess::NormalExit && code == 0) {
        job_state_ = QStringLiteral("succeeded");
        job_message_ = job_mode_ == QLatin1String("play") ? QStringLiteral("The session ended normally")
                                                          : QStringLiteral("Native machine prepared");
        job_stage_ = job_mode_ == QLatin1String("play") ? QStringLiteral("Session ended") : QStringLiteral("Prepared");
        job_progress_ = 1;
        result = QStringLiteral("ok");
    } else {
        job_state_ = QStringLiteral("failed");
        job_message_ = job_last_error_.isEmpty() ? QStringLiteral("Exited with code %1").arg(code) : job_last_error_;
        result = QStringLiteral("failed");
    }
    log_.append(QStringLiteral("# exit code %1").arg(code));
    if (const Entry* e = model_.find(job_entry_)) {
        Entry copy = *e;
        copy.lastResult = result;
        // A session starts only after preparation has completed.
        if (result == QLatin1String("ok") || job_session_started_ || result == QLatin1String("aot-miss")) copy.preparedAt = job_finished_;
        model_.upsert(copy);
        schedule_save();
    }
    const QString level = result == QLatin1String("ok") ? QStringLiteral("success")
                        : result == QLatin1String("failed") ? QStringLiteral("error") : QStringLiteral("warning");
    emit notify(level, job_title_, job_message_, {});
    emit jobChanged();
    changed();
}

void Launcher::stopJob() {
    if (!process_ || job_stopping_) return;
    job_stopping_ = true;
    job_stage_ = QStringLiteral("Stopping…");
    emit jobChanged();
    kill_tree(false);
    kill_timer_.start();
}

// Windows: taskkill without /F asks each window of the tree to close, so the
// native machine writes its save and diagnostics; /F follows after a grace period.
void Launcher::kill_tree(bool force) {
    if (!process_) return;
    const qint64 pid = process_->processId();
    if (pid <= 0) return;
#ifdef Q_OS_WIN
    QStringList arguments{QStringLiteral("/PID"), QString::number(pid), QStringLiteral("/T")};
    if (force) arguments << QStringLiteral("/F");
    QProcess killer;
    configure_child(killer);
    killer.start(QStringLiteral("taskkill"), arguments);
    killer.waitForFinished(5000);
    if (force && process_) process_->kill();
#else
    ::kill(-static_cast<pid_t>(pid), force ? SIGKILL : SIGTERM);
#endif
}

void Launcher::dismissJob() {
    if (process_) return;
    job_visible_ = false;
    emit jobChanged();
}

// ---------------------------------------------------------------- settings

QString Launcher::language() const { return settings_.value(QStringLiteral("language")).toString(QStringLiteral("auto")); }
void Launcher::setLanguage(const QString& v) {
    if (v == language()) return;
    settings_.insert(QStringLiteral("language"), v);
    save_settings();
    emit settingsChanged();
}
QString Launcher::libraryView() const { return settings_.value(QStringLiteral("libraryView")).toString(QStringLiteral("grid")); }
void Launcher::setLibraryView(const QString& v) {
    if (v == libraryView()) return;
    settings_.insert(QStringLiteral("libraryView"), v);
    save_settings();
    emit settingsChanged();
}
QString Launcher::librarySort() const { return settings_.value(QStringLiteral("librarySort")).toString(QStringLiteral("title")); }
void Launcher::setLibrarySort(const QString& v) {
    if (v == librarySort()) return;
    settings_.insert(QStringLiteral("librarySort"), v);
    save_settings();
    emit settingsChanged();
}
bool Launcher::reduceMotion() const { return settings_.value(QStringLiteral("reduceMotion")).toBool(false); }
void Launcher::setReduceMotion(bool v) {
    settings_.insert(QStringLiteral("reduceMotion"), v);
    save_settings();
    emit settingsChanged();
}
bool Launcher::downloadCovers() const { return settings_.value(QStringLiteral("downloadCovers")).toBool(true); }
void Launcher::setDownloadCovers(bool v) {
    if (v == downloadCovers()) return;
    settings_.insert(QStringLiteral("downloadCovers"), v);
    save_settings();
    covers_.setEnabled(v);
    if (v)
        for (const auto& entry : model_.entries()) request_cover(entry);
    emit settingsChanged();
}
bool Launcher::scanOnStart() const { return settings_.value(QStringLiteral("scanOnStart")).toBool(true); }
void Launcher::setScanOnStart(bool v) {
    settings_.insert(QStringLiteral("scanOnStart"), v);
    save_settings();
    emit settingsChanged();
}
QString Launcher::pythonPath() const { return settings_.value(QStringLiteral("pythonPath")).toString(); }
QString Launcher::devEnvironment() const { return settings_.value(QStringLiteral("devEnvironment")).toString(QStringLiteral("auto")); }
void Launcher::setDevEnvironment(const QString& v) {
    if (v == devEnvironment()) return;
    settings_.insert(QStringLiteral("devEnvironment"), v);
    save_settings();
    emit settingsChanged();
    checkToolchain();
}
QStringList Launcher::folders() const {
    QStringList list;
    for (const auto& value : settings_.value(QStringLiteral("folders")).toArray()) list << QDir::toNativeSeparators(value.toString());
    return list;
}

// ---------------------------------------------------------------- helpers

void Launcher::openFolder(const QString& path) const {
    // The README's content folders are created on request, inside the content root only.
    if (!QFileInfo::exists(path) && QDir::cleanPath(QDir::fromNativeSeparators(path)).startsWith(QDir::cleanPath(content_root()) + QLatin1Char('/')))
        QDir().mkpath(path);
    const QFileInfo info(path);
#ifdef Q_OS_WIN
    if (info.isFile()) {
        QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(info.absoluteFilePath())});
        return;
    }
#endif
    QDesktopServices::openUrl(QUrl::fromLocalFile(info.isFile() ? info.absolutePath() : info.absoluteFilePath()));
}
void Launcher::openUrl(const QString& url) const { QDesktopServices::openUrl(QUrl(url)); }
void Launcher::openProjectFile(const QString& relative) const {
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(root_).filePath(relative)));
}
void Launcher::copyText(const QString& text) const { QGuiApplication::clipboard()->setText(text); }

// ---------------------------------------------------------------- package

bool is_package(const QString& root) { return QFileInfo::exists(QDir(root).filePath(QStringLiteral("package.json"))); }

// N64_LAUNCHER_CLI_DATA keeps the UI tests' save checks out of the checkout's .local.
QString cli_data_dir(const QString& root) {
    const QString chosen = qEnvironmentVariable("N64_LAUNCHER_CLI_DATA");
    return chosen.isEmpty() ? QDir(root).filePath(QStringLiteral(".local")) : QDir(chosen).absolutePath();
}

QString Launcher::formatSize(double bytes) const {
    const QLocale locale = language() == QLatin1String("pt-BR") ? QLocale(QLocale::Portuguese, QLocale::Brazil) : QLocale();
    return locale.formattedDataSize(static_cast<qint64>(bytes), 1, QLocale::DataSizeTraditionalFormat);
}
QString Launcher::formatDate(double ms) const {
    if (ms <= 0) return {};
    const QLocale locale = language() == QLatin1String("pt-BR") ? QLocale(QLocale::Portuguese, QLocale::Brazil)
                         : language() == QLatin1String("en") ? QLocale(QLocale::English, QLocale::UnitedStates) : QLocale();
    return locale.toString(QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(ms)), QLocale::ShortFormat);
}
QString Launcher::formatDuration(double ms) const {
    const qint64 seconds = static_cast<qint64>(ms / 1000);
    return seconds >= 3600 ? QStringLiteral("%1:%2:%3").arg(seconds / 3600).arg(seconds / 60 % 60, 2, 10, QLatin1Char('0')).arg(seconds % 60, 2, 10, QLatin1Char('0'))
                           : QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}
} // namespace nl
