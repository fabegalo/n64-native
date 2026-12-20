#pragma once
// What differs between consoles: content, firmware roles and how the project's
// CLI is invoked. Everything else in the launcher is console-neutral.
#include "entry.hpp"

#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace nl::console {
QVariantMap brand();
QStringList scan_suffixes();   // lower case, without the dot
QStringList default_folders(); // relative to the content root, scanned when present
QStringList build_tools();     // executables preparation needs on PATH
QStringList file_filters();    // file dialog filters (English; the UI translates them)
// The project's CLI (inspect, achievements): next to the launcher in a package, or in
// the Release build of a checkout. Empty when neither exists.
QString cli_path(const QString& root);

// Firmware the user selected for a role, or the preferred ready one.
const Entry* active_firmware(const QVector<Entry>& entries, const QVariantMap& active, const QString& role);
QVariantList firmware_slots(const QVector<Entry>& entries, const QVariantMap& active, const QString& root);

struct Command {
    QStringList arguments;              // after the Python interpreter
    QMap<QString, QString> environment; // added to the child's environment
    bool developer_shell{};             // Windows: run inside scripts/devshell.cmd
    QString error;                      // why the entry cannot be prepared or started (English)
};
// mode: "prepare" or "play".
Command command(const Entry& entry, const QString& mode, const QVector<Entry>& entries, const QVariantMap& active,
                const QJsonObject& settings, const QString& root);
// Progress label for one line of CLI output, or empty to keep the current one.
QString stage(const QString& line, const QString& mode);
QString initial_stage(const QString& mode);
// Interactive sessions need a host adapter; the launcher drives the Windows client.
bool host_supported();
} // namespace nl::console
