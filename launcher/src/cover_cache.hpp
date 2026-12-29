#pragma once

#include <QHash>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QThreadPool>

class QNetworkAccessManager;
class QNetworkReply;

namespace nl {
// Only catalogue names leave the host. Hashes identify the private disk cache
// and allow multiple copies of a cartridge to share one request.
class CoverCache final : public QObject {
    Q_OBJECT
public:
    CoverCache(QString directory, QNetworkAccessManager& network);
    ~CoverCache() override;
    void setEnabled(bool enabled);
    void request(const QString& id, const QString& path, const QString& sha256);
    bool busy() const { return !waiting_.isEmpty(); }

signals:
    void ready(const QString& id, const QString& sha256, const QString& file);

private:
    void pump();
    void finish(const QString& hash, const QString& file = {});

    QString directory_;
    QNetworkAccessManager& network_;
    QThreadPool worker_;
    int saving_{};
    bool enabled_{true};
    QHash<QString, QSet<QString>> waiting_;
    QQueue<QPair<QString, QString>> pending_;
    QSet<QNetworkReply*> active_;
};
} // namespace nl
