#include "cover_cache.hpp"
#include "cover_index.hpp"

#include <QBuffer>
#include <QDir>
#include <QImageReader>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <memory>

namespace nl {
namespace {
constexpr qint64 kMaxCover = 2 * 1024 * 1024;
constexpr qint64 kMaxCache = 256 * 1024 * 1024;

bool validHash(const QString& hash) {
    static const QRegularExpression pattern(QStringLiteral("^[a-f0-9]{64}$"));
    return hash.size() == 64 && pattern.match(hash).hasMatch();
}

bool validPng(const QByteArray& bytes) {
    if (bytes.isEmpty() || bytes.size() > kMaxCover) return false;
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "png");
    reader.setAutoDetectImageFormat(false);
    const QSize size = reader.size();
    return !size.isEmpty() && size.width() <= 4096 && size.height() <= 4096 &&
           size.width() * size.height() <= 4 * 1024 * 1024 && !reader.read().isNull();
}

QString cachePath(const QString& directory, const QString& hash) {
    return QDir(directory).filePath(hash + QStringLiteral(".png"));
}

bool store(const QString& directory, const QString& hash, const QByteArray& bytes) {
    QDir dir(directory);
    const auto path = cachePath(directory, hash);
    if (!validPng(bytes) || QFileInfo(directory).isSymLink() || QFileInfo(path).isSymLink() ||
        !dir.mkpath(QStringLiteral("."))) return false;

    const auto files = dir.entryInfoList({QStringLiteral("*.png")}, QDir::Files | QDir::NoSymLinks, QDir::Time | QDir::Reversed);
    qint64 total = bytes.size();
    for (const auto& file : files)
        if (validHash(file.completeBaseName())) total += file.size();
    for (const auto& file : files) {
        if (total <= kMaxCache) break;
        if (validHash(file.completeBaseName()) && QFile::remove(file.absoluteFilePath())) total -= file.size();
    }
    QSaveFile file(path);
    return total <= kMaxCache && file.open(QIODevice::WriteOnly) &&
           file.write(bytes) == bytes.size() && file.commit();
}
} // namespace

CoverCache::CoverCache(QString directory, QNetworkAccessManager& network)
    : directory_(std::move(directory)), network_(network) {
    worker_.setMaxThreadCount(1); // serialize eviction and writes, keep hashing and image decoding off the UI thread
}

CoverCache::~CoverCache() {
    worker_.clear();
    worker_.waitForDone();
}

void CoverCache::setEnabled(bool enabled) {
    enabled_ = enabled;
    if (enabled) return;
    while (!pending_.isEmpty()) finish(pending_.dequeue().first);
    const auto replies = active_;
    for (auto* reply : replies) reply->abort();
}

void CoverCache::request(const QString& id, const QString& path, const QString& sha256) {
    const auto hash = sha256.toLower();
    if (!validHash(hash)) return;
    auto& ids = waiting_[hash];
    const bool running = !ids.isEmpty();
    ids.insert(id);
    if (running) return;
    worker_.start([this, path, hash, download = enabled_] {
        const auto file = cachePath(directory_, hash);
        const QFileInfo info(file);
        const bool safe = !QFileInfo(directory_).isSymLink() && !info.isSymLink();
        QFile cached(file);
        const bool hit = safe && info.isFile() && info.size() <= kMaxCover &&
                         cached.open(QIODevice::ReadOnly) && validPng(cached.read(kMaxCover + 1));
        const auto name = safe && !hit && download ? cover_key(path, hash) : QString();
        QMetaObject::invokeMethod(this, [this, hash, file, hit, name] {
            if (hit) return finish(hash, file);
            if (!enabled_ || name.isEmpty() || name.contains('/') || name.contains('\\')) return finish(hash);
            pending_.enqueue({hash, name});
            pump();
        }, Qt::QueuedConnection);
    });
}

void CoverCache::finish(const QString& hash, const QString& file) {
    const auto ids = waiting_.take(hash);
    if (!file.isEmpty())
        for (const auto& id : ids) emit ready(id, hash, file);
}

void CoverCache::pump() {
    while (active_.size() + saving_ < 2 && !pending_.isEmpty()) {
        const auto item = pending_.dequeue();
        const auto hash = item.first;
        QUrl url(QStringLiteral("https://raw.githubusercontent.com"));
        url.setPath(QStringLiteral("/libretro-thumbnails/" COVER_REPO "/master/Named_Boxarts/") +
                    item.second + QStringLiteral(".png"), QUrl::DecodedMode);
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(15000);
        auto* reply = network_.get(request);
        active_.insert(reply);
        reply->setReadBufferSize(kMaxCover + 1);
        QTimer::singleShot(30000, reply, [reply] { if (!reply->isFinished()) reply->abort(); });
        auto bytes = std::make_shared<QByteArray>();
        connect(reply, &QNetworkReply::readyRead, this, [reply, bytes] {
            bytes->append(reply->read(kMaxCover + 1 - bytes->size()));
            if (bytes->size() > kMaxCover) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, bytes, hash] {
            active_.remove(reply);
            reply->deleteLater();
            if (enabled_ && reply->error() == QNetworkReply::NoError &&
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
                bytes->append(reply->read(kMaxCover + 1 - bytes->size()));
                ++saving_;
                worker_.start([this, hash, bytes] {
                    const bool saved = store(directory_, hash, *bytes);
                    QMetaObject::invokeMethod(this, [this, hash, saved] {
                        --saving_;
                        finish(hash, saved ? cachePath(directory_, hash) : QString());
                        pump();
                    }, Qt::QueuedConnection);
                }, 1);
            } else {
                finish(hash);
            }
            pump();
        });
    }
}
} // namespace nl
