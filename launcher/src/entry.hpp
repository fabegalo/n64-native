#pragma once
// One library entry: a game or firmware file referenced where it is. The launcher
// stores what the project's importer reported about it; the file is never copied.
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

namespace nl {
struct Entry {
    QString id;          // stable: derived from the normalized path
    QString path;
    QString kind{QStringLiteral("game")}; // game | firmware
    QString role;        // firmware role, see console.cpp
    QString system;
    QString title;
    QString customTitle;
    QString headerTitle;
    QString region;
    QString status{QStringLiteral("pending")}; // pending | ready | unsupported | invalid | missing
    QString reasonCode;
    QString reasonArg;
    QString error;
    QString sha256;
    QString cover;       // local artwork next to the file, if any
    QStringList badges;
    QVariantList details;
    bool favorite{};
    qint64 added{};
    qint64 lastPlayed{};
    qint64 preparedAt{};
    qint64 size{};
    qint64 modified{};
    int playCount{};
    QString lastResult;  // ok | aot-miss | failed | stopped

    [[nodiscard]] QString displayTitle() const { return customTitle.isEmpty() ? title : customTitle; }
    [[nodiscard]] bool ready() const { return status == QLatin1String("ready"); }
    [[nodiscard]] QVariantMap toMap() const;
};

QString entry_id(const QString& path);
QString normalized_path(const QString& path);
QJsonObject to_json(const Entry& entry);
Entry entry_from_json(const QJsonObject& object);
// Applies one probe.py record. Keeps user data (favorite, title, history).
void apply_probe(Entry& entry, const QJsonObject& record);
// Artwork with the same base name: next to the file or in a covers/ folder beside it.
QString find_cover(const QString& path);
} // namespace nl
